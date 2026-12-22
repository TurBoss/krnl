// AMDGPU firmware file access shared by the GCN and RDNA drivers.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/firmware.h"

namespace fb::amd {

using fw::open_retry;

// Use large reads when a shared buffer is available. Small inline reads also work
// during early boot, before the shared memory window is ready.
struct FirmwareReader : fw::Reader {
    explicit FirmwareReader(abi::IoRing& io) : fw::Reader(io) {}

    // A non-null legacy flag also enables the headerless radeon/ search used by GCN.
    bool load(const char* chip, const char* part, uint8_t** out, size_t* len, bool* legacy = nullptr) const {
        static constexpr const char* dirs[] = {
            "/nfs/firmware/amdgpu/", "/lib/firmware/amdgpu/",
            "/nfs/firmware/radeon/", "/lib/firmware/radeon/",
        };
        char path[112];
        for (size_t i = 0; i < (legacy ? 4u : 2u); ++i) {
            if (usr::cstr_len(dirs[i]) + usr::cstr_len(chip) + usr::cstr_len(part) + 6u > sizeof(path)) return false;
            size_t p = usr::append_str(path, 0, dirs[i]);
            p = usr::append_str(path, p, chip);
            path[p++] = '_';
            p = usr::append_str(path, p, part);
            p = usr::append_str(path, p, ".bin");
            path[p] = '\0';
            if (read(path, out, len)) {
                if (legacy) *legacy = i >= 2u;
                return true;
            }
        }
        return false;
    }

private:
    bool read(const char* path, uint8_t** out_buf, size_t* out_len) const {
        return fw::Reader::read(path, out_buf, out_len, 64u, 1024u * 1024u);
    }
};

} // namespace fb::amd
