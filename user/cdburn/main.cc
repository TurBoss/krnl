// CD/DVD/BD optical disc writing utility (MMC-3 via /dev/blk0.ctl and /dev/blkN)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include <stdint.h>

namespace {

constexpr size_t kSectorBytes = 2048u;
constexpr size_t kChunkBytes  = 32768u; // 16 x 2048 B = 1 DVD ECC block

int parse_disk_num(const char* dev) {
    if (!dev) return -1;
    const char* p = strstr(dev, "blk");
    if (p) p += 3;
    else p = dev;
    if (*p < '0' || *p > '9') return -1;
    return atoi(p);
}

bool send_optical(int disk_num, const char* subcmd, char* reply_out, size_t reply_cap) {
    const int ctl = open("/dev/blk0.ctl", O_RDWR);
    if (ctl < 0) {
        fprintf(stderr, "cdburn: cannot open /dev/blk0.ctl\n");
        return false;
    }
    char cmd[96]{};
    const int n = snprintf(cmd, sizeof(cmd), "optical %d %s", disk_num, subcmd);
    if (n <= 0 || write(ctl, cmd, static_cast<size_t>(n)) != n) {
        close(ctl);
        return false;
    }
    if (reply_out && reply_cap > 0) {
        reply_out[0] = '\0';
        char buf[512]{};
        const ssize_t r = pread(ctl, buf, sizeof(buf) - 1u, 0);
        if (r > 0) {
            buf[r] = '\0';
            const char* tag = strstr(buf, "optical=[");
            if (tag) {
                tag += 9;
                const char* end = strchr(tag, ']');
                size_t len = end ? static_cast<size_t>(end - tag) : strlen(tag);
                if (len >= reply_cap) len = reply_cap - 1u;
                memcpy(reply_out, tag, len);
                reply_out[len] = '\0';
            }
        }
    }
    close(ctl);
    return true;
}

void usage() {
    fprintf(stderr,
            "usage:\n"
            "  cdburn info  /dev/blkN\n"
            "  cdburn blank /dev/blkN [fast|full]\n"
            "  cdburn write /dev/blkN <image.iso> [tao|sao]\n"
            "  cdburn eject /dev/blkN\n"
            "  cdburn load  /dev/blkN\n");
}

} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc < 3) {
        usage();
        return 1;
    }
    const char* action = argv[1];
    const int disk = parse_disk_num(argv[2]);
    if (disk < 0) {
        fprintf(stderr, "cdburn: invalid device '%s'\n", argv[2]);
        return 1;
    }

    char reply[160]{};
    if (strcmp(action, "info") == 0) {
        if (!send_optical(disk, "info", reply, sizeof(reply))) {
            fprintf(stderr, "cdburn: /dev/blk%d is not an optical drive\n", disk);
            return 1;
        }
        printf("blk%d: %s\n", disk, reply);
        return 0;
    }
    if (strcmp(action, "blank") == 0) {
        const char* mode = (argc >= 4 && strcmp(argv[3], "full") == 0) ? "blank full" : "blank fast";
        printf("cdburn: blanking /dev/blk%d (%s)...\n", disk, mode + 6);
        if (!send_optical(disk, mode, reply, sizeof(reply))) {
            fprintf(stderr, "cdburn: blank failed\n");
            return 1;
        }
        printf("cdburn: %s\n", reply);
        return 0;
    }
    if (strcmp(action, "eject") == 0 || strcmp(action, "load") == 0) {
        if (!send_optical(disk, action, reply, sizeof(reply))) {
            fprintf(stderr, "cdburn: %s failed\n", action);
            return 1;
        }
        printf("cdburn: %s\n", reply);
        return 0;
    }
    if (strcmp(action, "write") == 0) {
        if (argc < 4) {
            usage();
            return 1;
        }
        const char* iso_path = argv[3];
        const char* mode = (argc >= 5 && strcmp(argv[4], "sao") == 0) ? "prepare sao" : "prepare tao";

        const int in_fd = open(iso_path, O_RDONLY);
        if (in_fd < 0) {
            fprintf(stderr, "cdburn: cannot open image '%s'\n", iso_path);
            return 1;
        }

        if (!send_optical(disk, mode, reply, sizeof(reply))) {
            fprintf(stderr, "cdburn: prepare failed (%s)\n", reply[0] ? reply : "media not writable");
            close(in_fd);
            return 1;
        }
        printf("cdburn: /dev/blk%d %s, streaming %s...\n", disk, reply, iso_path);

        char dev_path[32]{};
        snprintf(dev_path, sizeof(dev_path), "/dev/blk%d", disk);
        const int out_fd = open(dev_path, O_WRONLY);
        if (out_fd < 0) {
            fprintf(stderr, "cdburn: cannot open %s for writing\n", dev_path);
            close(in_fd);
            return 1;
        }

        static uint8_t buf[kChunkBytes];
        uint64_t total_written = 0;
        for (;;) {
            size_t got = 0;
            while (got < kChunkBytes) {
                const ssize_t r = read(in_fd, buf + got, kChunkBytes - got);
                if (r <= 0) break;
                got += static_cast<size_t>(r);
            }
            if (got == 0) break;

            // Pad final partial optical sector to 2048 bytes (Mode 1).
            const size_t padded = (got + kSectorBytes - 1u) & ~(kSectorBytes - 1u);
            if (padded > got) memset(buf + got, 0, padded - got);

            const ssize_t w = pwrite(out_fd, buf, padded, static_cast<off_t>(total_written));
            if (w != static_cast<ssize_t>(padded)) {
                fprintf(stderr, "cdburn: write error at offset %llu\n", static_cast<unsigned long long>(total_written));
                close(out_fd);
                close(in_fd);
                return 1;
            }
            total_written += padded;
            if ((total_written % (1024u * 1024u)) == 0u) {
                printf("cdburn: %llu MiB written...\n", static_cast<unsigned long long>(total_written / (1024u * 1024u)));
            }
        }
        close(out_fd);
        close(in_fd);

        printf("cdburn: %llu KiB written, finalizing disc...\n", static_cast<unsigned long long>(total_written / 1024u));
        if (!send_optical(disk, "finalize", reply, sizeof(reply))) {
            fprintf(stderr, "cdburn: finalize failed\n");
            return 1;
        }
        printf("cdburn: done (%s)\n", reply);
        return 0;
    }

    usage();
    return 1;
}
