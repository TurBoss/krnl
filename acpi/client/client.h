// Access of drivers and tools to the ACPI service
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "acpi/client/value.h"
#include "user/common/shm_map.h"

namespace acpi {

class Client {
public:
    explicit Client(abi::IoRing& ring) : ring_(ring), page_(ring) {}
    ~Client() { if (fd_ >= 0) close(fd_); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // Runs a method or reads an object, args holds its nargs encoded arguments.
    // 0 and the value in reply(), kErrNoEnt without such an object, kErrIo when it failed.
    int32_t eval(const char* path, const Writer* args = nullptr);
    int32_t eval(const char* parent, const char* name, const Writer* args = nullptr); // an object of a device
    bool eval_int(const char* parent, const char* name, uint64_t* out);
    Reader reply() const { return {reply_.data(), reply_.size()}; }

    // Calls fn(path) for the present devices with this _HID or _CID.
    template <class F> void each(const char* id, const F& fn) {
        usr::Vec<char> all;
        if (!list(all)) return;
        for (const char* line = all.data(); *line;) {
            const char* end = line;
            while (*end && *end != '\n') ++end;
            usr::Vec<char> path;
            if (matches(line, end, id) && path_of(line, end, path)) fn(static_cast<const char*>(path.data()));
            line = *end ? end + 1 : end;
        }
    }

    bool list(usr::Vec<char>& out); // /acpi/devices with a final 0
    static bool matches(const char* line, const char* end, const char* id);
    static bool path_of(const char* line, const char* end, usr::Vec<char>& out);

private:
    void close(int32_t fd) { (void)usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 3)); }

    abi::IoRing& ring_;
    usr::SharedPage page_;
    int32_t fd_ = -1;
    usr::Vec<uint8_t> reply_;
};

} // namespace acpi
