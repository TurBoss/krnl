#include "../common/ring_client.h"

namespace {

uintptr_t syslogd_shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x00000010000A0000ULL;
#else
    return 0x100A0000U;
#endif
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 0, 0, 1));
    const uintptr_t va = syslogd_shm_va();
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

    // Read kernel tick count + kernel log ring (/dev/klog).
    uint32_t ticks = 0;
    const int32_t tfd = usr::p9_open(ring, "/dev/ticks", abi::kOpenRead);
    if (tfd >= 0) {
        usr::p9_read(ring, tfd, &ticks, sizeof(ticks));
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(tfd), 0, 0, 0, 3));
    }

    char kbuf[384]{};
    int32_t klen = 0;
    const int32_t kfd = usr::p9_open(ring, "/dev/klog", abi::kOpenRead);
    if (kfd >= 0) {
        klen = usr::p9_read(ring, kfd, kbuf, sizeof(kbuf) - 1);
        if (klen < 0) klen = 0;
        kbuf[klen] = '\0';
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(kfd), 0, 0, 0, 4));
    }

    // Ensure /fs/var directory exists, then persist timestamped kernel log to /fs/var/syslog.
    static constexpr char kVarDir[] = "/fs/var";
    int32_t mk = abi::kErrAgain;
    while (mk == abi::kErrAgain) {
        mk = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kMkdir, 0, reinterpret_cast<uintptr_t>(kVarDir),
                                                sizeof(kVarDir) - 1, 0, 5));
    }

    const int32_t lfd = open_sync("/fs/var/syslog", abi::kOpenWrite | abi::kOpenCreate);
    if (lfd < 0) {
        usr::queue_exit(ring, 2);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    size_t pos = 0;
    pos = usr::append_str(shm, pos, "[syslogd] t=");
    pos = usr::append_uint(shm, pos, ticks);
    pos = usr::append_str(shm, pos, "\n");
    for (int32_t i = 0; i < klen && pos < 500; ++i) {
        shm[pos++] = kbuf[i];
    }
    shm[pos] = '\0';

    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(lfd), 0, static_cast<uint32_t>(pos), 0, 6);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = static_cast<uint32_t>(shm_id);
    wr.offset = 0;
    while (usr::ring_call(ring, wr) == abi::kErrAgain) {}

    // FIFO sync barrier via kStat before closing/exiting.
    static constexpr char kLogPath[] = "/fs/var/syslog";
    abi::StatInfo st{};
    int32_t sr = abi::kErrAgain;
    while (sr == abi::kErrAgain) {
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kStat, 0, reinterpret_cast<uintptr_t>(kLogPath),
                                    sizeof(kLogPath) - 1, 0, 7);
        sq.aux[0] = reinterpret_cast<uintptr_t>(&st);
        sr = usr::ring_call(ring, sq);
    }
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(lfd), 0, 0, 0, 8));

    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
