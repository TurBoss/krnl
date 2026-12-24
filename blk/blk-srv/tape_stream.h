// Bytes of a tape file to and from the records on the tape
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/ring.h"

namespace blk {

// Clients read and write in pieces of any size. Writes are collected to records of `record` bytes, the last
// one of a file is shorter; a read hands out the bytes of one record, whatever length it has on the tape.
// Io has read(char*, uint32_t) and write(const char*, uint32_t) for one record, as TapeOps.
struct TapeStream {
    static constexpr uint32_t kDefaultRecord = 10240u; // 20 blocks of 512 bytes, as tar writes them

    char*    data = nullptr; // room for one record
    uint32_t room = 0;
    uint32_t record = 0;
    uint32_t block = 0;      // the drive takes multiples of this only, 0: any length
    uint32_t fill = 0;       // bytes collected for the next record
    uint32_t have = 0, taken = 0; // of the record that was read
    bool     writing = false;

    // The record length that is used: the wanted one where the drive and the room allow it.
    void begin(uint32_t wanted, uint32_t block_len) {
        block = block_len;
        fill = have = taken = 0;
        writing = false;
        record = wanted && wanted <= room ? wanted : (kDefaultRecord <= room ? kDefaultRecord : room);
        if (block) record = record / block * block;
        if (block && !record && block <= room) record = block;
    }

    bool usable() const { return data && record; }

    template <typename Io>
    int32_t flush(Io& io) {
        if (!fill) return abi::kErrOk;
        uint32_t len = fill;
        if (block && len % block) { // a block is written as a whole: zeros follow the data
            len = (len / block + 1u) * block;
            for (uint32_t i = fill; i < len; ++i) data[i] = 0;
        }
        const int32_t r = io.write(data, len);
        if (r < 0) return r;
        if (static_cast<uint32_t>(r) != len) return abi::kErrNoMem; // the tape ended within it
        fill = 0;
        return abi::kErrOk;
    }

    // The bytes taken, less than len only together with an error for the next call.
    template <typename Io>
    int32_t write(Io& io, const char* src, uint32_t len) {
        if (!usable()) return abi::kErrIo;
        if (!writing) {
            have = taken = 0;
            writing = true;
        }
        uint32_t done = 0;
        while (done < len) {
            if (fill == record) {
                const int32_t r = flush(io);
                if (r != abi::kErrOk) return done ? static_cast<int32_t>(done) : r;
            }
            const uint32_t n = len - done < record - fill ? len - done : record - fill;
            __builtin_memcpy(data + fill, src + done, n);
            fill += n;
            done += n;
        }
        return static_cast<int32_t>(done);
    }

    // Bytes of the current record; 0 at a filemark and at the end of the data.
    template <typename Io>
    int32_t read(Io& io, char* dst, uint32_t len) {
        if (!usable()) return abi::kErrIo;
        if (writing) {
            const int32_t r = flush(io);
            if (r != abi::kErrOk) return r;
            writing = false;
        }
        if (taken == have) {
            have = taken = 0;
            const int32_t r = io.read(data, block ? room / block * block : room);
            if (r <= 0) return r;
            have = static_cast<uint32_t>(r);
        }
        const uint32_t n = len < have - taken ? len : have - taken;
        __builtin_memcpy(dst, data + taken, n);
        taken += n;
        return static_cast<int32_t>(n);
    }

    // Before the tape moves or is given up: the collected bytes go out as the last record.
    template <typename Io>
    int32_t end(Io& io) {
        const int32_t r = writing ? flush(io) : static_cast<int32_t>(abi::kErrOk);
        fill = have = taken = 0;
        writing = false;
        return r;
    }
};

} // namespace blk
