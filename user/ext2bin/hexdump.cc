#include "libc/stdio.h"
#include "libc/unistd.h"

namespace {
constexpr char kHex[] = "0123456789abcdef";
void put_hex2(unsigned char b) {
    char s[3] = {kHex[(b >> 4) & 0xFu], kHex[b & 0xFu], '\0'};
    printf("%s", s);
}
void put_hex8(unsigned int v) {
    char s[9];
    for (int i = 7; i >= 0; --i) {
        s[7 - i] = kHex[(v >> (i * 4)) & 0xFu];
    }
    s[8] = '\0';
    printf("%s", s);
}
} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc < 2) {
        // Stdin pipe mode: compact hex bytes ("6b 72 6e 6c").
        unsigned char buf[256];
        bool first = true;
        for (;;) {
            ssize_t n = read(0, buf, sizeof(buf));
            if (n <= 0) break;
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n' || buf[i] == '\r') continue;
                if (!first) printf(" ");
                put_hex2(buf[i]);
                first = false;
            }
            if (static_cast<size_t>(n) < sizeof(buf)) break;
        }
        printf("\n");
        return 0;
    }
    FILE* in = fopen(argv[1], "r");
    if (!in) {
        fprintf(stderr, "hexdump: cannot open %s\n", argv[1]);
        return 1;
    }
    unsigned char buf[16];
    unsigned int off = 0;
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), in);
        if (n == 0) break;
        put_hex8(off);
        printf("  ");
        for (size_t i = 0; i < 16; ++i) {
            if (i < n) { put_hex2(buf[i]); printf(" "); }
            else printf("   ");
        }
        printf("|");
        for (size_t i = 0; i < n; ++i) {
            unsigned char c = buf[i];
            printf("%c", (c >= 32 && c < 127) ? static_cast<char>(c) : '.');
        }
        printf("|\n");
        off += static_cast<unsigned int>(n);
        if (n < sizeof(buf)) break;
    }
    fclose(in);
    return 0;
}
