// Access of drivers and tools to the ACPI service
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/client/client.h"
#include "user/common/read_all.h"

namespace acpi {

namespace {

constexpr uint32_t kChunk = 64; // fits in a message without shared memory

} // namespace

int32_t Client::eval(const char* path, const Writer* args) {
    reply_.clear();
    if (fd_ < 0) fd_ = usr::p9_open(ring_, "/dev/acpi/eval", abi::kOpenRead | abi::kOpenWrite);
    if (fd_ < 0) return fd_;
    Writer w;
    const size_t name = usr::cstr_len(path) + 1, extra = args ? args->out.size() : 0;
    w.put(4 + name + extra, 4);
    w.out.append(reinterpret_cast<const uint8_t*>(path), name);
    if (extra) w.out.append(args->out.data(), extra);
    if (w.out.failed()) return abi::kErrNoMem;
    for (size_t at = 0; at < w.out.size();) {
        const size_t n = w.out.size() - at < kChunk ? w.out.size() - at : kChunk;
        abi::Sqe q = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd_), reinterpret_cast<uintptr_t>(w.out.data() + at), static_cast<uint32_t>(n), 0, 4);
        q.flags = abi::kSqeFlagWaitReply;
        const int32_t r = usr::call_service(ring_, q);
        if (r < 0) return r;
        at += n;
    }
    for (;;) {
        const int32_t n = page_.read(fd_, reply_.size());
        if (n <= 0) return n;
        if (!reply_.append(reinterpret_cast<const uint8_t*>(page_.data()), static_cast<size_t>(n))) return abi::kErrNoMem;
    }
}

int32_t Client::eval(const char* parent, const char* name, const Writer* args) {
    usr::Vec<char> p;
    p.append(parent, usr::cstr_len(parent));
    if (p.size() > 1) p.push('.');
    p.append(name, usr::cstr_len(name) + 1);
    return p.failed() ? static_cast<int32_t>(abi::kErrNoMem) : eval(p.data(), args);
}

bool Client::eval_int(const char* parent, const char* name, uint64_t* out) {
    return eval(parent, name) == 0 && reply().next_int(*out);
}

bool Client::list(usr::Vec<char>& out) { return usr::read_all(ring_, "/dev/acpi/devices", out); }

bool Client::matches(const char* line, const char* end, const char* id) {
    const size_t n = usr::cstr_len(id);
    for (const char* p = line; p + n <= end; ++p) {
        if (p == line || (p[-1] != '=' && p[-1] != ',') || (p + n < end && p[n] != ' ' && p[n] != ',')) continue;
        size_t i = 0;
        while (i < n && p[i] == id[i]) ++i;
        if (i == n) return true;
    }
    return false;
}

bool Client::path_of(const char* line, const char* end, usr::Vec<char>& out) {
    const char* e = line;
    while (e < end && *e != '\t') ++e;
    return out.append(line, static_cast<size_t>(e - line)) && out.push('\0');
}

} // namespace acpi
