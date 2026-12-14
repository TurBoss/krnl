// Shared helpers of the i2cdetect/i2cget/i2cset/i2cdump tools: /dev/i2c/<n> request/response
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/i2c.h"
#include "abi/ring.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace i2ctool {

inline const char* err_str(int32_t e) {
    switch (e) {
    case abi::kErrInval:       return "invalid argument";
    case abi::kErrPerm:        return "permission denied (force needs uid 0)";
    case abi::kErrNoEnt:       return "no such adapter";
    case abi::kErrNotImpl:     return "not supported by adapter";
    case abi::kErrTimedOut:    return "timeout";
    case abi::kI2cErrNak:      return "no acknowledge";
    case abi::kI2cErrArbLost:  return "arbitration lost";
    case abi::kI2cErrBusy:     return "bus busy";
    case abi::kI2cErrProto:    return "protocol error";
    case abi::kI2cErrPec:      return "PEC mismatch";
    case abi::kI2cErrStuck:    return "bus stuck";
    case abi::kI2cErrDenied:   return "protected address (use -f as root)";
    default:                   return "I/O error";
    }
}

// Prints a server text node; chunks of at most 2047 bytes end on a short read or NUL.
inline bool cat_text(const char* path) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    char buf[2047];
    for (;;) {
        const ssize_t r = read(fd, buf, sizeof(buf));
        if (r <= 0) break;
        const size_t got = strnlen(buf, static_cast<size_t>(r));
        fwrite(buf, 1, got, stdout);
        if (got < sizeof(buf)) break;
    }
    close(fd);
    return true;
}

inline bool parse_num(const char* s, long lo, long hi, long* out) {
    char* end = nullptr;
    const long v = static_cast<long>(strtoul(s, &end, 0));
    if (!end || *end || end == s || v < lo || v > hi) return false;
    *out = v;
    return true;
}

inline int open_bus(const char* arg) {
    long bus = 0;
    if (!parse_num(arg, 0, 9999, &bus)) {
        fprintf(stderr, "invalid bus number '%s'\n", arg);
        return -1;
    }
    char path[32];
    snprintf(path, sizeof(path), "/dev/i2c/%ld", bus);
    const int fd = open(path, O_RDWR);
    if (fd < 0) fprintf(stderr, "cannot open %s (is i2c-srv running?)\n", path);
    return fd;
}

// One request/response round trip; returns the transaction status, fills out with reply data.
inline int32_t call(int fd, const abi::I2cReq& req, const uint8_t* payload, size_t plen, uint8_t* out, size_t cap,
                    size_t* out_len) {
    const size_t n = sizeof(req) + plen;
    uint8_t* buf = static_cast<uint8_t*>(malloc(n > sizeof(abi::I2cResp) + cap ? n : sizeof(abi::I2cResp) + cap));
    if (!buf) return abi::kErrNoMem;
    memcpy(buf, &req, sizeof(req));
    if (plen) memcpy(buf + sizeof(req), payload, plen);
    (void)write(fd, buf, n);
    const ssize_t r = read(fd, buf, sizeof(abi::I2cResp) + cap);
    int32_t st = abi::kErrInval;
    if (r >= static_cast<ssize_t>(sizeof(abi::I2cResp))) {
        abi::I2cResp resp;
        memcpy(&resp, buf, sizeof(resp));
        st = resp.status;
        size_t got = resp.len;
        if (got > static_cast<size_t>(r) - sizeof(resp)) got = static_cast<size_t>(r) - sizeof(resp);
        if (got > cap) got = cap;
        if (out && got) memcpy(out, buf + sizeof(resp), got);
        if (out_len) *out_len = got;
    }
    free(buf);
    return st;
}

inline int32_t smbus(int fd, uint16_t addr, bool read, abi::I2cSmbusOp op, uint8_t cmd, uint16_t flags,
                     const uint8_t* wdata, size_t wlen, uint8_t* out, size_t cap, size_t* out_len) {
    abi::I2cReq r{};
    r.op = static_cast<uint16_t>(abi::I2cReqOp::kSmbus);
    r.flags = flags;
    r.addr = addr;
    r.read = read ? 1 : 0;
    r.smbus = static_cast<uint8_t>(op);
    r.cmd = cmd;
    r.len = static_cast<uint16_t>(wlen);
    return call(fd, r, wdata, wlen, out, cap, out_len);
}

inline int32_t info(int fd, abi::I2cAdapterInfo* out) {
    abi::I2cReq r{};
    r.op = static_cast<uint16_t>(abi::I2cReqOp::kInfo);
    size_t got = 0;
    const int32_t st = call(fd, r, nullptr, 0, reinterpret_cast<uint8_t*>(out), sizeof(*out), &got);
    return (st == 0 && got != sizeof(*out)) ? abi::kErrInval : st;
}

// Leading -f/-y options; returns the index of the first positional argument.
inline int options(int argc, char** argv, bool* force) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; ++i) {
        for (const char* p = argv[i] + 1; *p; ++p) {
            if (*p == 'f') *force = true;
            else if (*p != 'y') return -1;
        }
    }
    return i;
}

} // namespace i2ctool
