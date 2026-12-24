// What programs that make or check a file system need of their surroundings; the same code runs on the host for tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/fmt.h"
#include "common/vec.h"

namespace usr {

struct VolumeIo { // of whole sectors
    void* ctx = nullptr;
    bool (*read)(void* ctx, uint64_t off, void* buf, size_t len) = nullptr;
    bool (*write)(void* ctx, uint64_t off, const void* buf, size_t len) = nullptr;
    void (*print)(void* ctx, const char* line, size_t len) = nullptr;

    bool get(uint64_t off, void* buf, size_t len) const { return read(ctx, off, buf, len); }
    bool put(uint64_t off, const void* buf, size_t len) const { return write(ctx, off, buf, len); }

    bool zero(uint64_t off, uint64_t len) const {
        Vec<uint8_t> none;
        if (!none.resize(len < 65536u ? static_cast<size_t>(len) : 65536u)) return false;
        if (!none.empty()) __builtin_memset(none.data(), 0, none.size());
        for (size_t n = 0; len > 0; off += n, len -= n) {
            n = len < none.size() ? static_cast<size_t>(len) : none.size();
            if (!put(off, none.data(), n)) return false;
        }
        return true;
    }

    void vsay(const char* pattern, va_list ap) const {
        Vec<char> line;
        abi::vformat([&](const char* s, size_t n) { (void)line.append(s, n); }, pattern, ap);
        if (print && !line.empty()) print(ctx, line.data(), line.size());
    }
    [[gnu::format(printf, 2, 3)]] void say(const char* pattern, ...) const {
        va_list ap;
        va_start(ap, pattern);
        vsay(pattern, ap);
        va_end(ap);
    }
};

// As fsck(8) wants them
enum FsckStatus : int { kFsckClean = 0, kFsckRepaired = 1, kFsckDamaged = 4, kFsckFailed = 8, kFsckUsage = 16 };

} // namespace usr
