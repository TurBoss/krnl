#include "../common/ring_client.h"

namespace {

uintptr_t nc_shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x00000010000d0000ULL;
#else
    return 0x100d0000U;
#endif
}

bool has_suffix(const char* buf, size_t len, const char* sfx) {
    const size_t sl = usr::cstr_len(sfx);
    if (len < sl) return false;
    for (size_t i = 0; i < sl; ++i) {
        if (buf[len - sl + i] != sfx[i]) return false;
    }
    return true;
}

} // namespace

// Standalone Plan 9 netcat utility (/net/tcp/clone -> listen or connect streaming).
extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 0, 0, 10));
    const uintptr_t shm_va = nc_shm_va();
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id), shm_va, 4096, 0, 11));
    char* shm_buf = reinterpret_cast<char*>(shm_va);

    auto shm_rd = [&](int32_t fd, char* out, size_t cap) -> size_t {
        shm_buf[0] = '\0';
        abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), 0,
                                    static_cast<uint32_t>(cap - 1), 0, 12);
        rd.flags = abi::kSqeFlagShm;
        rd.aux[0] = static_cast<uint32_t>(shm_id);
        rd.offset = 0;
        usr::ring_call(ring, rd);
        size_t n = 0;
        while (n + 1 < cap && shm_buf[n] != '\0') { out[n] = shm_buf[n]; ++n; }
        out[n] = '\0';
        return n;
    };
    auto wr_str = [&](int32_t fd, const char* s, size_t n) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                           reinterpret_cast<uintptr_t>(s), static_cast<uint32_t>(n), 0, 13));
    };
    auto open_sync = [&](const char* path, uint32_t flags) -> int32_t {
        int32_t fd = abi::kErrAgain;
        while (fd == abi::kErrAgain) fd = usr::p9_open(ring, path, flags);
        return fd;
    };
    auto cl_fd = [&](int32_t fd) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 17));
    };

    char args[64]{};
    const int32_t afd = usr::p9_open(ring, "/proc/args", abi::kOpenRead);
    if (afd >= 0) {
        const int32_t n = usr::p9_read(ring, afd, args, sizeof(args) - 1);
        cl_fd(afd);
        if (n > 0) args[n] = '\0';
    }

    // Listen mode: "-l <port>" -> accept 1 client, reassemble stream until "END", reply "NC-OK:<stream>".
    if (args[0] == '-' && args[1] == 'l' && args[2] == ' ') {
        const char* port_s = args + 3;
        int32_t lclone = open_sync("/net/tcp/clone", abi::kOpenRead);
        if (lclone < 0) { usr::queue_exit(ring, 1); abi::sys_ring_enter(&ring, 0); for (;;) {} }
        char cid[16]{};
        shm_rd(lclone, cid, sizeof(cid));

        char ctl_path[32]{}, lis_path[32]{};
        size_t p = usr::append_str(ctl_path, 0, "/net/tcp/");
        p = usr::append_str(ctl_path, p, cid);
        p = usr::append_str(ctl_path, p, "/ctl");
        ctl_path[p] = '\0';

        p = usr::append_str(lis_path, 0, "/net/tcp/");
        p = usr::append_str(lis_path, p, cid);
        p = usr::append_str(lis_path, p, "/listen");
        lis_path[p] = '\0';

        int32_t lctl = open_sync(ctl_path, abi::kOpenRead | abi::kOpenWrite);
        char acmd[32]{};
        p = usr::append_str(acmd, 0, "announce ");
        p = usr::append_str(acmd, p, port_s);
        acmd[p] = '\0';
        wr_str(lctl, acmd, p);

        int32_t llis = open_sync(lis_path, abi::kOpenRead);
        char acc_id[16]{};
        for (uint32_t tries = 0; tries < 500 && acc_id[0] == '\0'; ++tries) {
            shm_rd(llis, acc_id, sizeof(acc_id));
            if (acc_id[0] == '\0') usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 14));
        }

        uint32_t exit_code = 2;
        if (acc_id[0] != '\0') {
            char data_path[32]{}, actl_path[32]{};
            p = usr::append_str(data_path, 0, "/net/tcp/");
            p = usr::append_str(data_path, p, acc_id);
            p = usr::append_str(data_path, p, "/data");
            data_path[p] = '\0';

            p = usr::append_str(actl_path, 0, "/net/tcp/");
            p = usr::append_str(actl_path, p, acc_id);
            p = usr::append_str(actl_path, p, "/ctl");
            actl_path[p] = '\0';

            int32_t adata = open_sync(data_path, abi::kOpenRead | abi::kOpenWrite);
            int32_t actl = open_sync(actl_path, abi::kOpenRead | abi::kOpenWrite);

            char stream[256]{};
            size_t slen = 0;
            for (uint32_t tries = 0; tries < 500 && !has_suffix(stream, slen, "END"); ++tries) {
                char chunk[128]{};
                const size_t cn = shm_rd(adata, chunk, sizeof(chunk));
                if (cn > 0) {
                    for (size_t i = 0; i < cn && slen + 1 < sizeof(stream); ++i) stream[slen++] = chunk[i];
                    stream[slen] = '\0';
                } else {
                    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 15));
                }
            }
            if (has_suffix(stream, slen, "END")) {
                char reply[300]{};
                size_t rp = usr::append_str(reply, 0, "NC-OK:");
                for (size_t i = 0; i < slen && rp + 1 < sizeof(reply); ++i) reply[rp++] = stream[i];
                reply[rp] = '\0';
                wr_str(adata, reply, rp);
                for (uint32_t y = 0; y < 10; ++y) {
                    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 16));
                }
                exit_code = 0;
            }
            wr_str(actl, "close", 5);
            cl_fd(adata);
            cl_fd(actl);
        }
        wr_str(lctl, "close", 5);
        cl_fd(llis);
        cl_fd(lctl);
        cl_fd(lclone);
        usr::queue_exit(ring, exit_code);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
