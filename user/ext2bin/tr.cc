#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

size_t expand_set(const char* spec, char* out, size_t cap) {
    size_t n = 0;
    for (size_t i = 0; spec[i] != '\0' && n + 1 < cap; ) {
        if (spec[i + 1] == '-' && spec[i + 2] != '\0' && spec[i] <= spec[i + 2]) {
            for (char c = spec[i]; c <= spec[i + 2] && n + 1 < cap; ++c) out[n++] = c;
            i += 3;
        } else {
            out[n++] = spec[i++];
        }
    }
    out[n] = '\0';
    return n;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    bool del_mode = false;
    const char* s1 = nullptr;
    const char* s2 = nullptr;
    if (argc >= 3 && strcmp(argv[1], "-d") == 0) {
        del_mode = true;
        s1 = argv[2];
    } else if (argc >= 3) {
        s1 = argv[1];
        s2 = argv[2];
    } else {
        fprintf(stderr, "usage: tr [-d] <set1> [set2]\n");
        return 1;
    }
    char set1[128]{}, set2[128]{};
    const size_t n1 = expand_set(s1, set1, sizeof(set1));
    const size_t n2 = s2 ? expand_set(s2, set2, sizeof(set2)) : 0;

    static char buf[1024];
    ssize_t n = read(0, buf, sizeof(buf) - 1);
    if (n <= 0) return 0;
    for (ssize_t i = 0; i < n; ++i) {
        char c = buf[i];
        int idx = -1;
        for (size_t k = 0; k < n1; ++k) {
            if (set1[k] == c) { idx = static_cast<int>(k); break; }
        }
        if (del_mode) {
            if (idx >= 0) continue;
            printf("%c", c);
        } else {
            if (idx >= 0 && n2 > 0) {
                size_t j = static_cast<size_t>(idx);
                if (j >= n2) j = n2 - 1;
                c = set2[j];
            }
            printf("%c", c);
        }
    }
    return 0;
}
