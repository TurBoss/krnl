#include "../common/ring_client.h"

namespace {

bool contains(const char* hay, size_t hay_len, const char* pat, size_t pat_len) {
    if (pat_len == 0) return true;
    if (pat_len > hay_len) return false;
    for (size_t i = 0; i + pat_len <= hay_len; ++i) {
        size_t j = 0;
        while (j < pat_len && hay[i + j] == pat[j]) ++j;
        if (j == pat_len) return true;
    }
    return false;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    char pat[64]{};
    size_t pat_len = 0;
    const int32_t afd = usr::p9_open(ring, "/proc/args", abi::kOpenRead);
    if (afd >= 0) {
        const int32_t n = usr::p9_read(ring, afd, pat, sizeof(pat) - 1);
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(afd), 0, 0, 0, 1));
        if (n > 0) pat_len = static_cast<size_t>(n);
    }
    while (pat_len > 0 && (pat[pat_len - 1] == '\n' || pat[pat_len - 1] == '\r' || pat[pat_len - 1] == ' ')) {
        --pat_len;
    }
    pat[pat_len] = '\0';

    char in[256];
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
    in[in_len] = '\0';

    char out[256];
    size_t out_len = 0;
    size_t line_start = 0;
    for (size_t i = 0; i <= in_len; ++i) {
        if (i == in_len || in[i] == '\n') {
            const size_t llen = i - line_start;
            if (llen > 0 && contains(in + line_start, llen, pat, pat_len)) {
                if (out_len > 0 && out_len + 1 < sizeof(out)) out[out_len++] = '\n';
                for (size_t k = 0; k < llen && out_len + 1 < sizeof(out); ++k) {
                    out[out_len++] = in[line_start + k];
                }
            }
            line_start = i + 1;
        }
    }

    if (out_len > 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, 1,
                                           reinterpret_cast<uintptr_t>(out),
                                           static_cast<uint32_t>(out_len), 0, 2));
    }
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, 0, 0, 0, 0, 3));
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, 1, 0, 0, 0, 4));
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
