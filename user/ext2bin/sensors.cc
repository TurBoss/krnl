// sensors: print hardware-monitoring readings from every /dev/hwmon/<source> provider node
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/hwmon.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

// Whole text node into a growing buffer; libc reads at most 2047 bytes per chunk here so a
// short chunk ends the loop, and a NUL marks the end of server text (see hwmon::read_slice).
char* slurp(const char* path, size_t* len) {
    constexpr size_t kChunk = 2047;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return nullptr;
    size_t cap = 4096, n = 0;
    char* buf = static_cast<char*>(malloc(cap + 1));
    while (buf) {
        if (n + kChunk > cap) {
            char* nb = static_cast<char*>(realloc(buf, cap * 2 + 1));
            if (!nb) break;
            buf = nb;
            cap *= 2;
        }
        const ssize_t r = read(fd, buf + n, kChunk);
        if (r <= 0) break;
        const size_t got = strnlen(buf + n, static_cast<size_t>(r));
        n += got;
        if (got < kChunk) break;
    }
    close(fd);
    if (buf) buf[n] = '\0';
    *len = n;
    return buf;
}

void print_node(const char* path, bool raw, char* last_dev, size_t last_cap) {
    size_t len = 0;
    char* text = slurp(path, &len);
    if (!text) return;
    for (size_t i = 0; i < len;) {
        size_t e = i;
        while (e < len && text[e] != '\n') ++e;
        hwmon::Reading r;
        if (raw) {
            fwrite(text + i, 1, e - i, stdout);
            fputc('\n', stdout);
        } else if (hwmon::parse_line(text + i, e - i, &r)) {
            char dev[96];
            if (r.addr != hwmon::kNoAddr) {
                snprintf(dev, sizeof(dev), "%s-%s-%02x", r.chip, r.bus, r.addr);
            } else {
                snprintf(dev, sizeof(dev), "%s-%s", r.chip, r.bus);
            }
            if (strcmp(dev, last_dev) != 0) {
                printf("%s%s\n", last_dev[0] ? "\n" : "", dev);
                snprintf(last_dev, last_cap, "%s", dev);
            }
            char val[32];
            const hwmon::TypeDesc& t = hwmon::kTypes[static_cast<size_t>(r.type)];
            if (r.error) {
                printf("%-8s %s (error %d)\n", r.ch, "N/A", r.error);
            } else if (r.fault) {
                printf("%-8s FAULT%s%s\n", r.ch, r.label[0] ? "     " : "", r.label);
            } else {
                hwmon::format_value(r.type, r.value, val, sizeof(val));
                printf("%-8s %10s %-4s %s\n", r.ch, val, t.display, r.label);
            }
        }
        i = e + 1;
    }
    free(text);
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const bool raw = argc > 1 && strcmp(argv[1], "-u") == 0;
    if (argc > 1 && !raw) {
        fprintf(stderr, "usage: sensors [-u]\n  -u  raw provider lines\n");
        return 2;
    }
    size_t len = 0;
    char* list = slurp("/dev", &len);
    if (!list) {
        fprintf(stderr, "sensors: cannot list /dev\n");
        return 1;
    }
    constexpr size_t kPrefixLen = sizeof(hwmon::kNodeDir) - sizeof("/dev");  // "hwmon/"
    char last[96] = "";
    int nodes = 0;
    for (size_t i = 0; i < len;) {
        while (i < len && (list[i] == ' ' || list[i] == '\n')) ++i;
        size_t e = i;
        while (e < len && list[e] != ' ' && list[e] != '\n') ++e;
        if (e - i > kPrefixLen && strncmp(list + i, hwmon::kNodeDir + 5, kPrefixLen - 1) == 0 && list[i + kPrefixLen - 1] == '/') {
            char path[96];
            snprintf(path, sizeof(path), "/dev/%.*s", static_cast<int>(e - i), list + i);
            print_node(path, raw, last, sizeof(last));
            ++nodes;
        }
        i = e;
    }
    free(list);
    if (!nodes) {
        fprintf(stderr, "sensors: no hardware-monitoring providers (/dev/hwmon/*)\n");
        return 1;
    }
    return 0;
}
