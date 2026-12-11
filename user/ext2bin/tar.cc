#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

namespace {

void write_octal(unsigned char* dst, size_t width, unsigned long val) {
    dst[width - 1] = '\0';
    for (size_t i = width - 1; i > 0; --i) {
        dst[i - 1] = static_cast<unsigned char>('0' + (val & 7ul));
        val >>= 3;
    }
}

unsigned long parse_octal(const unsigned char* src, size_t width) {
    unsigned long v = 0;
    size_t i = 0;
    while (i < width && (src[i] == ' ' || src[i] == '\0')) ++i;
    while (i < width && src[i] >= '0' && src[i] <= '7') {
        v = (v << 3) | static_cast<unsigned long>(src[i] - '0');
        ++i;
    }
    return v;
}

const char* base_name(const char* path) {
    const char* p = path;
    const char* last = path;
    while (*p) {
        if (*p == '/' && p[1] != '\0') last = p + 1;
        ++p;
    }
    return last;
}

int do_create(const char* archive, int nfiles, char** files) {
    int out = open(archive, O_RDWR | O_CREAT | O_TRUNC);
    if (out < 0) {
        fprintf(stderr, "tar: cannot create %s\n", archive);
        return 1;
    }
    size_t out_off = 0;
    static unsigned char fbuf[8192];
    static unsigned char hdr[512];
    for (int f = 0; f < nfiles; ++f) {
        struct stat st{};
        if (stat(files[f], &st) != 0) {
            fprintf(stderr, "tar: cannot stat %s\n", files[f]);
            close(out);
            return 1;
        }
        size_t total = static_cast<size_t>(st.st_size);
        if (total > sizeof(fbuf)) total = sizeof(fbuf);
        int in = open(files[f], O_RDONLY);
        if (in < 0) {
            fprintf(stderr, "tar: cannot open %s\n", files[f]);
            close(out);
            return 1;
        }
        size_t in_off = 0;
        while (in_off < total) {
            size_t chunk = total - in_off;
            if (chunk > 512) chunk = 512;
            ssize_t n = pread(in, fbuf + in_off, chunk, in_off);
            if (n <= 0) break;
            in_off += static_cast<size_t>(n);
        }
        close(in);
        total = in_off;

        memset(hdr, 0, 512);
        const char* name = base_name(files[f]);
        size_t nlen = strlen(name);
        if (nlen > 99) nlen = 99;
        memcpy(hdr, name, nlen);
        write_octal(hdr + 100, 8, 0644);
        write_octal(hdr + 108, 8, 0);
        write_octal(hdr + 116, 8, 0);
        write_octal(hdr + 124, 12, total);
        write_octal(hdr + 136, 12, 0);
        memset(hdr + 148, ' ', 8);
        hdr[156] = '0';
        memcpy(hdr + 257, "ustar", 6);
        hdr[263] = '0';
        hdr[264] = '0';
        unsigned long csum = 0;
        for (size_t i = 0; i < 512; ++i) csum += hdr[i];
        write_octal(hdr + 148, 7, csum);
        hdr[155] = ' ';

        if (pwrite(out, hdr, 512, out_off) != 512) { close(out); return 1; }
        out_off += 512;
        size_t off = 0;
        while (off < total) {
            size_t w = total - off;
            if (w > 512) w = 512;
            if (pwrite(out, fbuf + off, w, out_off) != static_cast<ssize_t>(w)) { close(out); return 1; }
            out_off += w;
            off += w;
        }
        const size_t pad = (512 - (total % 512)) % 512;
        if (pad > 0) {
            static unsigned char z[512]{};
            if (pwrite(out, z, pad, out_off) != static_cast<ssize_t>(pad)) { close(out); return 1; }
            out_off += pad;
        }
    }
    static unsigned char eof_blk[512]{};
    pwrite(out, eof_blk, 512, out_off); out_off += 512;
    pwrite(out, eof_blk, 512, out_off);
    close(out);
    return 0;
}

int do_list_or_extract(const char* archive, bool extract, const char* dest_dir) {
    struct stat st{};
    if (stat(archive, &st) != 0) {
        fprintf(stderr, "tar: cannot stat %s\n", archive);
        return 1;
    }
    const size_t arc_size = static_cast<size_t>(st.st_size);
    int in = open(archive, O_RDONLY);
    if (in < 0) {
        fprintf(stderr, "tar: cannot open %s\n", archive);
        return 1;
    }
    size_t in_off = 0;
    static unsigned char hdr[512];
    static unsigned char blk[512];
    while (in_off + 512 <= arc_size) {
        if (pread(in, hdr, 512, in_off) != 512) break;
        in_off += 512;
        bool all_zero = true;
        for (size_t i = 0; i < 512; ++i) {
            if (hdr[i] != 0) { all_zero = false; break; }
        }
        if (all_zero) break;
        char name[101]{};
        memcpy(name, hdr, 100);
        const unsigned long sz = parse_octal(hdr + 124, 12);
        if (!extract) {
            printf("%s %u\n", name, static_cast<unsigned>(sz));
            in_off += ((sz + 511ul) / 512ul) * 512ul;
        } else {
            char out_path[160];
            if (dest_dir && dest_dir[0] != '\0') {
                snprintf(out_path, sizeof(out_path), "%s/%s", dest_dir, base_name(name));
            } else {
                snprintf(out_path, sizeof(out_path), "%s", base_name(name));
            }
            int out = open(out_path, O_RDWR | O_CREAT | O_TRUNC);
            if (out < 0) {
                fprintf(stderr, "tar: cannot extract %s\n", out_path);
                close(in);
                return 1;
            }
            unsigned long rem = sz;
            size_t out_off = 0;
            while (rem > 0 && in_off + 512 <= arc_size) {
                if (pread(in, blk, 512, in_off) != 512) { close(out); close(in); return 1; }
                in_off += 512;
                const size_t w = (rem < 512ul) ? static_cast<size_t>(rem) : 512u;
                if (pwrite(out, blk, w, out_off) != static_cast<ssize_t>(w)) { close(out); close(in); return 1; }
                out_off += w;
                rem -= w;
            }
            close(out);
        }
    }
    close(in);
    return 0;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: tar -cf <arc> <files...> | tar -tf <arc> | tar -xf <arc> [dir]\n");
        return 1;
    }
    if (strcmp(argv[1], "-cf") == 0 && argc >= 4) {
        return do_create(argv[2], argc - 3, argv + 3);
    }
    if (strcmp(argv[1], "-tf") == 0) {
        return do_list_or_extract(argv[2], false, nullptr);
    }
    if (strcmp(argv[1], "-xf") == 0) {
        const char* dir = (argc >= 4) ? argv[3] : nullptr;
        return do_list_or_extract(argv[2], true, dir);
    }
    fprintf(stderr, "tar: unknown flags %s\n", argv[1]);
    return 1;
}
