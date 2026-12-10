#include "../common/ring_client.h"
#include "usr/usr.h"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    uint64_t lines = 0;
    uint64_t words = 0;
    uint64_t bytes = 0;
    bool in_word = false;

    char buf[128];
    for (;;) {
        int32_t n = abi::kErrAgain;
        while (n == abi::kErrAgain) {
            n = usr::read(ring, 0, buf, sizeof(buf));
        }
        if (n <= 0) break;
        for (int32_t i = 0; i < n; ++i) {
            const char c = buf[i];
            ++bytes;
            if (c == '\n') ++lines;
            const bool is_ws = (c == ' ' || c == '\t' || c == '\n' || c == '\r');
            if (is_ws) {
                in_word = false;
            } else if (!in_word) {
                in_word = true;
                ++words;
            }
        }
    }
    if (bytes > 0 && lines == 0) lines = 1;

    char out[96];
    size_t pos = 0;
    pos = usr::append_str(out, pos, "lines=");
    pos = usr::append_uint(out, pos, lines);
    pos = usr::append_str(out, pos, " words=");
    pos = usr::append_uint(out, pos, words);
    pos = usr::append_str(out, pos, " bytes=");
    pos = usr::append_uint(out, pos, bytes);
    out[pos] = '\0';

    usr::write(ring, 1, out, pos);
    usr::close(ring, 0);
    usr::close(ring, 1);
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
