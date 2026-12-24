// Plays samples that the program puts straight into the ring of its stream (abi/audio.h)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/audio.h"
#include "common/pcm_position.h"
#include "common/ring_client.h"

namespace usr {

class PcmStream {
public:
    // path: /dev/snd/pcmC*D0p; returns 0 or the error
    int32_t open(abi::IoRing& ring, const char* path, const abi::PcmParams& params) {
        _fd = p9_open(ring, path, abi::kOpenRead | abi::kOpenWrite | abi::kOpenCloseOnExec);
        if (_fd < 0) return _fd;
        int32_t r = request(ring, abi::kPcmParams, &params, sizeof(params));
        if (r >= 0) r = attach(ring);
        if (r < 0) close(ring);
        return r < 0 ? r : 0;
    }
    // What is in the ring plays on.
    void close(abi::IoRing& ring) {
        if (_header) (void)shm_unmap(ring, _info.shm_id);
        if (_fd >= 0) (void)ring_call(ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(_fd), 0, 0, 0, 301));
        _header = nullptr, _fd = -1;
    }
    explicit operator bool() const { return _header != nullptr; }

    uint32_t frame() const { return _info.params.channels * (_info.params.bits / 8u); }
    uint32_t bytes() const { return _info.bytes; }
    uint32_t queued() const { // bytes that are not played yet
        const int32_t n = _size.distance(played(), _at);
        return n > 0 ? static_cast<uint32_t>(n) : 0u;
    }
    // Where the next samples go: `n` becomes the bytes there is room for in one piece, at most n.
    uint8_t* room(uint32_t& n) {
        const uint32_t from = played();
        if (_size.distance(from, _at) < 0) _at = _size.add(from, __atomic_load_n(&_header->running, __ATOMIC_SEQ_CST) ? _info.lead : 0u);
        const uint32_t off = _size.offset(_at), left = _info.bytes - static_cast<uint32_t>(_size.distance(from, _at)), whole = left - left % frame();
        if (n > whole) n = whole;
        if (n > _info.bytes - off) n = _info.bytes - off;
        return _data + off;
    }
    // Plays n bytes that have been put there.
    bool commit(abi::IoRing& ring, uint32_t n) {
        _at = _size.add(_at, n);
        __atomic_store_n(&_header->written, _at, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&_header->running, __ATOMIC_SEQ_CST)) return true;
        const uint8_t any = 0;
        return request(ring, abi::kPcmStart, &any, sizeof(any)) >= 0;
    }
    // Waits until more has been played, up to ms.
    void wait(abi::IoRing& ring, uint32_t ms) {
        const uint32_t seen = played();
        __atomic_store_n(&_header->waiting, 1u, __ATOMIC_SEQ_CST);
        if (!__atomic_load_n(&_header->running, __ATOMIC_SEQ_CST)) return;
        abi::Sqe s = make_sqe(abi::OpCode::kFutexWait, 0, reinterpret_cast<uintptr_t>(&_header->played), 0, seen, 302);
        s.aux[0] = ms;
        (void)ring_call(ring, s);
    }

private:
    uint32_t played() const { return __atomic_load_n(&_header->played, __ATOMIC_SEQ_CST); }

    int32_t request(abi::IoRing& ring, uint64_t at, const void* p, uint32_t n) {
        abi::Sqe s = make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(_fd), reinterpret_cast<uintptr_t>(p), n, 0, 303);
        s.flags = abi::kSqeFlagWaitReply, s.aux[1] = at;
        return call_service(ring, s);
    }

    int32_t attach(abi::IoRing& ring) {
        const int32_t shm = ring_call(ring, make_sqe(abi::OpCode::kShmCreate, 0, 0, sizeof(_info), 0, 304));
        if (shm <= 0) return abi::kErrNoMem;
        int32_t r = abi::kErrNoMem;
        if (const uintptr_t va = shm_map(ring, static_cast<uint32_t>(shm))) {
            abi::Sqe s = make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(_fd), 0, sizeof(_info), 0, 305);
            s.flags = abi::kSqeFlagShm, s.aux[0] = static_cast<uint32_t>(shm), s.aux[1] = abi::kPcmParams;
            r = call_service(ring, s);
            if (r == static_cast<int32_t>(sizeof(_info))) __builtin_memcpy(&_info, reinterpret_cast<const void*>(va), sizeof(_info));
            else if (r >= 0) r = abi::kErrIo;
        }
        (void)shm_unmap(ring, static_cast<uint32_t>(shm));
        if (r < 0) return r;
        const uintptr_t va = shm_map(ring, _info.shm_id);
        if (!va) return abi::kErrNoMem;
        _header = reinterpret_cast<abi::PcmRing*>(va), _data = reinterpret_cast<uint8_t*>(va + abi::kPcmRingData);
        _size.bytes = _info.bytes, _size.wrap = _info.wrap, _at = 0;
        return 0;
    }

    int32_t _fd = -1;
    abi::PcmInfo _info{};
    abi::PcmRing* _header = nullptr;
    uint8_t* _data = nullptr;
    RingSize _size{};
    uint32_t _at = 0;
};

} // namespace usr
