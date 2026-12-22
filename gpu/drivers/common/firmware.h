// Firmware and microcode files of GPU drivers: /nfs/firmware/<name>, then /lib/firmware/<name>
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"
#include "usr/usr.h"

namespace fb::fw {

inline int32_t open_retry(abi::IoRing& ring, const char* path, uint32_t flags) {
    int32_t fd = abi::kErrAgain;
    for (uint32_t retry = 0; retry < 500u && fd == abi::kErrAgain; ++retry) {
        fd = usr::p9_open(ring, path, flags);
        if (fd == abi::kErrAgain) usr::sleep_ms(ring, 1u);
    }
    return fd;
}

// Large reads through a shared buffer when one is available; small inline reads also work during early boot, before
// the shared memory window is ready.
struct Reader {
    abi::IoRing& ring;
    uint32_t shm_id = 0;
    const uint8_t* shm_buf = nullptr;

    explicit Reader(abi::IoRing& io) : ring(io) {
        const int32_t sid = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 32768u, 0, 154));
        if (sid <= 0) return;
        shm_buf = reinterpret_cast<const uint8_t*>(usr::shm_map(ring, static_cast<uint32_t>(sid), 32768u));
        if (shm_buf) shm_id = static_cast<uint32_t>(sid);
        else usr::shm_unmap(ring, static_cast<uint32_t>(sid));
    }
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    ~Reader() { if (shm_id) usr::shm_unmap(ring, shm_id); }

    // The whole file in a buffer of usr::malloc, which the caller frees with usr::free
    bool read(const char* path, uint8_t** out_buf, size_t* out_len, size_t min_bytes = 1, size_t max_bytes = 4u << 20) const;
    // name relative to the firmware directories, e.g. "sgi/mgras/hq3.bin"
    bool load(const char* name, uint8_t** out_buf, size_t* out_len, size_t min_bytes = 1, size_t max_bytes = 4u << 20) const {
        static constexpr const char* dirs[] = {"/nfs/firmware/", "/lib/firmware/"};
        char path[128];
        for (const char* d : dirs) {
            if (usr::cstr_len(d) + usr::cstr_len(name) + 1u > sizeof(path)) return false;
            const size_t p = usr::append_str(path, usr::append_str(path, 0, d), name);
            path[p] = '\0';
            if (read(path, out_buf, out_len, min_bytes, max_bytes)) return true;
        }
        return false;
    }
};

inline bool Reader::read(const char* path, uint8_t** out_buf, size_t* out_len, size_t min_bytes, size_t max_bytes) const {
    *out_buf = nullptr;
    *out_len = 0;
    abi::StatInfo st{};
    int32_t sr = abi::kErrAgain;
    for (uint32_t retry = 0; retry < 500u && sr == abi::kErrAgain; ++retry) {
        abi::Sqe ssq = usr::make_sqe(abi::OpCode::kStat, 0, reinterpret_cast<uintptr_t>(path),
                                     static_cast<uint32_t>(usr::cstr_len(path)), 0, 155);
        ssq.aux[0] = reinterpret_cast<uintptr_t>(&st);
        sr = usr::ring_call(ring, ssq);
        if (sr == abi::kErrAgain) usr::sleep_ms(ring, 1u);
    }
    if (sr != 0 || st.kind != 1u || st.size < min_bytes || st.size > max_bytes) return false;
    const size_t target_bytes = static_cast<size_t>(st.size);
    auto* out = static_cast<uint8_t*>(usr::malloc(target_bytes));
    if (!out) return false;

    const int32_t fd = open_retry(ring, path, abi::kOpenRead);
    if (fd < 0) {
        usr::free(out);
        return false;
    }
    size_t pos = 0;
    bool ok = true;
    const bool shm = shm_id != 0u && shm_buf != nullptr;
    while (pos < target_bytes) {
        const size_t rem = target_bytes - pos;
        const size_t chunk = shm ? (rem > 32768u ? 32768u : rem) : (rem > 64u ? 64u : rem);
        abi::Sqe sq{};
        if (shm) {
            sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(chunk), 0, 155);
            sq.flags = abi::kSqeFlagShm;
            sq.aux[0] = shm_id;
            sq.offset = 0;
            sq.aux[1] = static_cast<uint64_t>(pos);
        } else {
            sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), reinterpret_cast<uintptr_t>(out + pos),
                               static_cast<uint32_t>(chunk), 0, 155);
            sq.aux[1] = static_cast<uint64_t>(pos);
        }
        int32_t r = abi::kErrAgain;
        for (uint32_t retry = 0; retry < 2000u && r == abi::kErrAgain; ++retry) {
            r = usr::ring_call(ring, sq);
            if (r == abi::kErrAgain) usr::sleep_ms(ring, 1u);
        }
        if (r <= 0) {
            ok = false;
            break;
        }
        const size_t got = static_cast<size_t>(r) < chunk ? static_cast<size_t>(r) : chunk;
        if (shm)
            for (size_t i = 0; i < got; ++i) out[pos + i] = shm_buf[i];
        pos += got;
    }
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 155));
    if (!ok || pos != target_bytes) {
        usr::free(out);
        return false;
    }
    *out_buf = out;
    *out_len = pos;
    return true;
}

} // namespace fb::fw
