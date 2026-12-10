#include "../common/ring_client.h"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    uint8_t in[32];
    size_t in_len = 0;
    for (;;) {
        int32_t n = abi::kErrAgain;
        while (n == abi::kErrAgain) {
            n = usr::p9_read(ring, 0, in + in_len, sizeof(in) - in_len);
        }
        if (n <= 0) break;
        in_len += static_cast<size_t>(n);
        if (in_len >= sizeof(in)) break;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    char out[128];
    size_t pos = 0;
    const size_t lim = in_len < 16 ? in_len : 16;
    for (size_t i = 0; i < lim && pos + 3 < sizeof(out); ++i) {
        if (i > 0) out[pos++] = ' ';
        out[pos++] = kHex[(in[i] >> 4) & 0xFu];
        out[pos++] = kHex[in[i] & 0xFu];
    }

    if (pos > 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, 1,
                                           reinterpret_cast<uintptr_t>(out),
                                           static_cast<uint32_t>(pos), 0, 2));
    }
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, 0, 0, 0, 0, 3));
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, 1, 0, 0, 0, 4));
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
