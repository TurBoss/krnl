// mt: moves a tape and tells its state, through the control file of blk-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

constexpr char kControl[] = "/dev/blk0.ctl";

struct Operation {
    const char* name;
    const char* command; // of blk-srv
    bool        count;
    bool        wait;    // the drive works on after the command: wait until it is ready
};

constexpr Operation kOperations[] = {
    {"rewind", "rewind", false, true},   {"fsf", "fsf", true, false},        {"bsf", "bsf", true, false},
    {"fsr", "fsr", true, false},         {"bsr", "bsr", true, false},        {"eod", "eod", false, false},
    {"seod", "eod", false, false},       {"weof", "weof", true, false},      {"eof", "weof", true, false},
    {"erase", "erase", false, true},     {"offline", "offline", false, false}, {"rewoffl", "offline", false, false},
    {"eject", "offline", false, false},  {"load", "load", false, true},      {"retension", "retension", false, true},
    {"setblk", "record", true, false},   {"status", "status", false, false},
};

int tape_number(const char* device) {
    const char* p = strstr(device, "tape");
    if (!p || p[4] < '0' || p[4] > '9') return -1;
    return atoi(p + 4);
}

// The answer of the drive to "status", empty if it gave none.
bool send(int tape, const char* command, const char* count, char* reply, size_t reply_cap) {
    const int ctl = open(kControl, O_RDWR);
    if (ctl < 0) return false;
    char text[96];
    const int n = count ? snprintf(text, sizeof(text), "tape %d %s %s", tape, command, count)
                        : snprintf(text, sizeof(text), "tape %d %s", tape, command);
    const bool ok = n > 0 && write(ctl, text, static_cast<size_t>(n)) == n;
    const int error = errno;
    if (ok && reply && reply_cap) {
        reply[0] = '\0';
        char buf[1024];
        const ssize_t r = pread(ctl, buf, sizeof(buf) - 1u, 0);
        if (r > 0) {
            buf[r] = '\0';
            if (const char* tag = strstr(buf, "tape=[")) {
                tag += 6;
                const char* end = strchr(tag, ']');
                size_t len = end ? static_cast<size_t>(end - tag) : strlen(tag);
                if (len >= reply_cap) len = reply_cap - 1u;
                memcpy(reply, tag, len);
                reply[len] = '\0';
            }
        }
    }
    close(ctl);
    errno = error;
    return ok;
}

void usage() {
    fprintf(stderr, "usage: mt [-f /dev/tapeN] <operation> [count]\n"
                    "  rewind  fsf  bsf  fsr  bsr  eod  weof  erase  offline  load  retension  status\n"
                    "  setblk <bytes>: the length of the records that are written\n");
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* device = getenv("TAPE");
    if (!device) device = "/dev/tape0";
    int arg = 1;
    if (arg + 1 < argc && strcmp(argv[arg], "-f") == 0) {
        device = argv[arg + 1];
        arg += 2;
    }
    if (arg >= argc || argc > arg + 2) {
        usage();
        return 1;
    }
    const int tape = tape_number(device);
    if (tape < 0) {
        fprintf(stderr, "mt: %s is not a tape\n", device);
        return 1;
    }
    const Operation* op = nullptr;
    for (const Operation& o : kOperations) if (strcmp(argv[arg], o.name) == 0) op = &o;
    const char* count = arg + 1 < argc ? argv[arg + 1] : nullptr;
    if (!op || (count && !op->count) || (!count && strcmp(op->command, "record") == 0)) {
        usage();
        return 1;
    }
    char reply[200]{};
    if (!send(tape, op->command, count, reply, sizeof(reply))) {
        fprintf(stderr, "mt: %s: %s\n", device, strerror(errno));
        return 1;
    }
    if (strcmp(op->command, "status") == 0) printf("%s: %s\n", device, reply);
    while (op->wait) {
        if (!send(tape, "status", nullptr, reply, sizeof(reply))) {
            fprintf(stderr, "mt: %s: %s\n", device, strerror(errno));
            return 1;
        }
        if (strncmp(reply, "busy", 4) != 0) break;
        sleep(1);
    }
    return 0;
}
