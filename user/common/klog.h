// One line for the kernel log, which is on the screen as well
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"
#include "common/vec.h"

namespace usr {

#ifdef KRNL_HOST_TEST
inline void (*g_klog_sink)(const char*, size_t) = nullptr; // where a test wants the lines
#endif

// Collects the text and writes it in one go; needs the heap.
class KlogLine {
public:
    explicit KlogLine(abi::IoRing& ring) : ring_(ring) {}
    KlogLine(const KlogLine&) = delete;
    KlogLine& operator=(const KlogLine&) = delete;
    ~KlogLine() {
#ifndef KRNL_HOST_TEST
        const int32_t fd = text_.push('\n') ? p9_open(ring_, "/dev/klog", abi::kOpenWrite) : -1;
        if (fd < 0) return;
        ring_call(ring_, make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd), reinterpret_cast<uintptr_t>(text_.data()),
                                  static_cast<uint32_t>(text_.size()), 0, 0));
        ring_call(ring_, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 0));
#else
        (void)ring_;
        if (g_klog_sink) g_klog_sink(text_.data(), text_.size());
#endif
    }
    KlogLine& s(const char* t) {
        (void)text_.append(t, cstr_len(t));
        return *this;
    }
    KlogLine& u(uint32_t v) {
        char b[20];
        (void)text_.append(b, append_uint(b, 0, v));
        return *this;
    }
    KlogLine& x(uint32_t v, uint32_t digits = 8) {
        while (digits-- > 0) (void)text_.push("0123456789abcdef"[v >> (digits * 4u) & 15u]);
        return *this;
    }

private:
    abi::IoRing& ring_;
    Vec<char> text_{};
};

} // namespace usr
