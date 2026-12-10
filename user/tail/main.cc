#include "../common/ring_client.h"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    uint32_t max_lines = 5;
    const int32_t afd = usr::p9_open(ring, "/proc/args", abi::kOpenRead);
    if (afd >= 0) {
        char abuf[32]{};
        const int32_t n = usr::p9_read(ring, afd, abuf, sizeof(abuf) - 1);
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(afd), 0, 0, 0, 1));
        if (n > 0) {
            uint32_t v = 0;
            for (int32_t i = 0; i < n; ++i) {
                if (abuf[i] >= '0' && abuf[i] <= '9') {
                    v = v * 10u + static_cast<uint32_t>(abuf[i] - '0');
                }
            }
            if (v > 0) max_lines = v;
        }
    }

    char in[512];
    size_t in_len = 0;
    for (;;) {
        int32_t n = abi::kErrAgain;
        while (n == abi::kErrAgain) {
            n = usr::p9_read(ring, 0, in + in_len, sizeof(in) - 1 - in_len);
        }
        if (n <= 0) break;
        in_len += static_cast<size_t>(n);
        if (in_len + 1 >= sizeof(in)) break;
    }

    // Walk backwards from the end to find the start of the last max_lines lines.
    size_t start = 0;
    if (in_len > 0) {
        size_t pos = in_len;
        if (pos > 0 && in[pos - 1] == '\n') --pos;
        uint32_t found = 0;
        while (pos > 0) {
            --pos;
            if (in[pos] == '\n') {
                ++found;
                if (found >= max_lines) {
                    start = pos + 1;
                    break;
                }
            }
        }
    }

    const size_t out_len = in_len - start;
    if (out_len > 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, 1,
                                           reinterpret_cast<uintptr_t>(in + start),
                                           static_cast<uint32_t>(out_len), 0, 2));
    }
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, 0, 0, 0, 0, 3));
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, 1, 0, 0, 0, 4));
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
