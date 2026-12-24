// SCSI stream commands (SSC): tape drives with records, filemarks and the end of data
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "abi/ring.h"
#include "scsi/scsi.h"

namespace blk::scsi::ssc {

constexpr uint8_t kOpRewind         = 0x01u;
constexpr uint8_t kOpReadLimits     = 0x05u;
constexpr uint8_t kOpRead6          = 0x08u;
constexpr uint8_t kOpWrite6         = 0x0Au;
constexpr uint8_t kOpWriteFilemarks = 0x10u;
constexpr uint8_t kOpSpace          = 0x11u;
constexpr uint8_t kOpModeSelect6    = 0x15u;
constexpr uint8_t kOpErase          = 0x19u;
constexpr uint8_t kOpModeSense6     = 0x1Au;
constexpr uint8_t kOpLoadUnload     = 0x1Bu;
constexpr uint8_t kOpReadPosition   = 0x34u;

constexpr uint8_t kSpaceBlocks = 0u, kSpaceFilemarks = 1u, kSpaceEndOfData = 3u;

constexpr uint8_t kKeyRecovered = 0x1u, kKeyNotReady = 0x2u, kKeyUnitAttention = 0x6u, kKeyDataProtect = 0x7u,
                  kKeyBlankCheck = 0x8u, kKeyVolumeOverflow = 0xDu;
constexpr uint8_t kAscBecomingReady = 0x04u, kAscNoMedium = 0x3Au;

constexpr uint32_t kMaxTransfer = 0xFFFFFFu; // the length of READ(6) and WRITE(6) has 24 bits

// What a command ended with. The flags and the residue are those of fixed format sense data.
struct Reply {
    bool    good = false;
    uint8_t key = 0, asc = 0, ascq = 0;
    bool    filemark = false, eom = false, ili = false;
    bool    has_residue = false;
    int32_t residue = 0; // requested minus transferred: bytes of a record, or blocks of the fixed length
};

inline Reply reply_of(const ScsiCmd& c) {
    Reply r{};
    r.good = c.status == kScsiStatusGood;
    const uint8_t* s = c.sense;
    const uint8_t code = s[0] & 0x7Fu;
    if (code == 0x70u || code == 0x71u) {
        r.key = s[2] & 0x0Fu;
        r.filemark = (s[2] & 0x80u) != 0u;
        r.eom = (s[2] & 0x40u) != 0u;
        r.ili = (s[2] & 0x20u) != 0u;
        r.has_residue = (s[0] & 0x80u) != 0u;
        r.residue = static_cast<int32_t>(abi::rd_be32(s + 3));
        r.asc = s[12];
        r.ascq = s[13];
    } else if (code == 0x72u || code == 0x73u) {
        r.key = s[1] & 0x0Fu;
        r.asc = s[2];
        r.ascq = s[3];
    }
    return r;
}

struct Tape {
    uint32_t block = 0;      // length of the blocks, 0: every write is a record of its own length
    uint32_t min_block = 0, max_block = 0; // of a record, max 0: no limit known
    uint8_t  density = 0;
    bool     protect = false;
    bool     wrote = false;       // records since the last filemark: it is written before the tape moves elsewhere
    bool     end_of_data = false;
    bool     filemark_next = false; // blocks before a filemark were given out: the next read tells of it
    bool     no_space_next = false; // the last write passed the early warning: the next one tells of it
};

template <typename Exec>
Reply simple(Exec& exec, uint8_t op, uint8_t b1 = 0, uint32_t count = 0, uint8_t b4 = 0) {
    uint8_t cdb[6] = {op, b1, static_cast<uint8_t>(count >> 16), static_cast<uint8_t>(count >> 8),
                      static_cast<uint8_t>(count | b4), 0u};
    return exec(cdb, 6u, ScsiDir::kNone, nullptr, 0u);
}

inline int32_t not_ready_error(const Reply& r) {
    if (r.asc == kAscNoMedium) return abi::kErrNoMedium;
    if (r.key == kKeyNotReady && r.asc == kAscBecomingReady) return abi::kErrBusy; // rewinding, loading, erasing
    return abi::kErrIo;
}

// kErrOk if a tape is in and at rest. A unit attention (new tape, reset) is taken as told.
template <typename Exec>
int32_t ready(Exec& exec) {
    Reply r{};
    for (int tries = 0; tries < 3; ++tries) {
        r = simple(exec, kScsiOpTestUnitReady);
        if (r.good) return abi::kErrOk;
        if (r.key != kKeyUnitAttention) break;
    }
    return not_ready_error(r);
}

// Records of any length where the drive takes them, else its one block length.
template <typename Exec>
int32_t open(Exec& exec, Tape& t) {
    const int32_t st = ready(exec);
    if (st != abi::kErrOk) return st;
    t = Tape{};

    uint8_t limits[6]{};
    const uint8_t limits_cdb[6] = {kOpReadLimits, 0u, 0u, 0u, 0u, 0u};
    const bool has_limits = exec(limits_cdb, 6u, ScsiDir::kIn, limits, sizeof(limits)).good;
    if (has_limits) {
        t.max_block = abi::rd_be32(limits) & 0xFFFFFFu;
        t.min_block = abi::rd_be16(limits + 4);
    }

    uint8_t mode[12]{};
    const uint8_t sense_cdb[6] = {kOpModeSense6, 0u, 0u, 0u, sizeof(mode), 0u};
    if (!exec(sense_cdb, 6u, ScsiDir::kIn, mode, sizeof(mode)).good || mode[3] < 8u) return abi::kErrIo;
    t.protect = (mode[2] & 0x80u) != 0u;
    t.density = mode[4];
    t.block = abi::rd_be32(mode + 8) & 0xFFFFFFu;

    const bool fixed_only = has_limits && t.min_block == t.max_block && t.max_block != 0u;
    const uint32_t want = fixed_only ? t.max_block : 0u;
    if (want == t.block) return abi::kErrOk;
    uint8_t select[12]{};
    select[2] = 0x10u; // buffered: a write is good once the drive has the data
    select[3] = 8u;
    select[4] = t.density;
    select[9] = static_cast<uint8_t>(want >> 16);
    select[10] = static_cast<uint8_t>(want >> 8);
    select[11] = static_cast<uint8_t>(want);
    const uint8_t select_cdb[6] = {kOpModeSelect6, 0x10u, 0u, 0u, sizeof(select), 0u};
    if (exec(select_cdb, 6u, ScsiDir::kOut, select, sizeof(select)).good) t.block = want;
    else if (t.block == 0u && want != 0u) return abi::kErrIo;
    return abi::kErrOk;
}

// One record, or blocks up to len. 0 at a filemark and at the end of the data; kErrNoMem if the record is longer.
template <typename Exec>
int32_t read(Exec& exec, Tape& t, char* buf, uint32_t len) {
    if (!len || len > kMaxTransfer || (t.block && len % t.block)) return abi::kErrInval;
    if (t.filemark_next) {
        t.filemark_next = false;
        return 0;
    }
    if (t.end_of_data) return 0;
    const uint32_t count = t.block ? len / t.block : len;
    const uint8_t cdb[6] = {kOpRead6, static_cast<uint8_t>(t.block ? 1u : 0u), static_cast<uint8_t>(count >> 16),
                            static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count), 0u};
    const Reply r = exec(cdb, 6u, ScsiDir::kIn, buf, len);
    if (r.good) return static_cast<int32_t>(len);
    // without a residue nothing is known to be there
    const int64_t left = r.has_residue ? r.residue : static_cast<int64_t>(count);
    const int64_t got = (static_cast<int64_t>(count) - left) * (t.block ? t.block : 1u);
    const bool in_range = got >= 0 && got <= len;
    if (r.key == kKeyBlankCheck) {
        t.end_of_data = true;
        return in_range && t.block ? static_cast<int32_t>(got) : 0;
    }
    if (r.filemark) {
        if (!t.block || !in_range || got == 0) return 0;
        t.filemark_next = true;
        return static_cast<int32_t>(got);
    }
    if (r.ili) {
        if (t.block) return abi::kErrIo; // the tape has blocks of another length
        return left > 0 && in_range ? static_cast<int32_t>(got) : static_cast<int32_t>(abi::kErrNoMem);
    }
    if ((r.key == 0u || r.key == kKeyRecovered) && in_range) return r.has_residue ? static_cast<int32_t>(got) : static_cast<int32_t>(len);
    return abi::kErrIo;
}

// One record of len bytes, or blocks. kErrNoMem at the end of the tape, once after the early warning, too.
template <typename Exec>
int32_t write(Exec& exec, Tape& t, const char* buf, uint32_t len) {
    if (!len || len > kMaxTransfer || (t.block && len % t.block)) return abi::kErrInval;
    if (!t.block && ((t.max_block && len > t.max_block) || len < t.min_block)) return abi::kErrInval;
    if (t.protect) return abi::kErrPerm;
    if (t.no_space_next) {
        t.no_space_next = false;
        return abi::kErrNoMem;
    }
    const uint32_t count = t.block ? len / t.block : len;
    const uint8_t cdb[6] = {kOpWrite6, static_cast<uint8_t>(t.block ? 1u : 0u), static_cast<uint8_t>(count >> 16),
                            static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count), 0u};
    const Reply r = exec(cdb, 6u, ScsiDir::kOut, const_cast<char*>(buf), len);
    t.end_of_data = false;
    t.filemark_next = false;
    if (r.good) {
        t.wrote = true;
        return static_cast<int32_t>(len);
    }
    if (r.key == kKeyDataProtect) {
        t.protect = true;
        return abi::kErrPerm;
    }
    if (r.key == kKeyVolumeOverflow) return abi::kErrNoMem;
    if (r.eom && (r.key == 0u || r.key == kKeyRecovered)) {
        const int64_t left = r.has_residue ? r.residue : 0;
        const int64_t done = (static_cast<int64_t>(count) - left) * (t.block ? t.block : 1u);
        // a record is on the tape as a whole or not at all
        if (done <= 0 || done > len || (!t.block && done != len)) return abi::kErrNoMem;
        t.wrote = true;
        t.no_space_next = true;
        return static_cast<int32_t>(done);
    }
    return abi::kErrIo;
}

// Ends what was written with a filemark, before the tape moves or is given up.
template <typename Exec>
bool finish(Exec& exec, Tape& t) {
    if (!t.wrote) return true;
    t.wrote = false;
    const Reply r = simple(exec, kOpWriteFilemarks, 0u, 1u);
    return r.good || (r.eom && (r.key == 0u || r.key == kKeyRecovered));
}

enum class Move : uint8_t { kRewind, kUnload, kLoad, kRetension, kErase };

// Starts a movement that takes long and returns: the drive is not ready until it is done (kErrBusy).
template <typename Exec>
int32_t move(Exec& exec, Tape& t, Move m) {
    if (m == Move::kErase && t.protect) return abi::kErrPerm;
    const bool finished = finish(exec, t);
    t.end_of_data = t.filemark_next = t.no_space_next = false;
    constexpr uint8_t kImmed = 0x01u, kEraseLong = 0x01u, kEraseImmed = 0x02u;
    Reply r{};
    switch (m) {
    case Move::kRewind:    r = simple(exec, kOpRewind, kImmed); break;
    case Move::kUnload:    r = simple(exec, kOpLoadUnload, kImmed, 0u, 0x00u); break;
    case Move::kLoad:      r = simple(exec, kOpLoadUnload, kImmed, 0u, 0x01u); break;
    case Move::kRetension: r = simple(exec, kOpLoadUnload, kImmed, 0u, 0x03u); break;
    case Move::kErase:     r = simple(exec, kOpErase, kEraseImmed | kEraseLong); break;
    }
    if (!r.good) return r.key == kKeyDataProtect ? static_cast<int32_t>(abi::kErrPerm) : not_ready_error(r);
    return finished ? abi::kErrOk : static_cast<int32_t>(abi::kErrIo);
}

// Over `count` filemarks or records, back if negative; to the end of the data with kSpaceEndOfData.
// kErrIo if the tape ends before, or a filemark comes while records are counted.
template <typename Exec>
int32_t space(Exec& exec, Tape& t, uint8_t what, int32_t count) {
    if (count < -0x800000 || count > 0x7FFFFF) return abi::kErrInval;
    const bool finished = finish(exec, t);
    t.end_of_data = t.filemark_next = t.no_space_next = false;
    const Reply r = simple(exec, kOpSpace, what, static_cast<uint32_t>(count) & 0xFFFFFFu);
    if (!r.good) {
        if (r.key == kKeyBlankCheck) t.end_of_data = true;
        return r.key == kKeyNotReady ? not_ready_error(r) : static_cast<int32_t>(abi::kErrIo);
    }
    if (what == kSpaceEndOfData) t.end_of_data = true;
    return finished ? abi::kErrOk : static_cast<int32_t>(abi::kErrIo);
}

template <typename Exec>
int32_t write_filemarks(Exec& exec, Tape& t, uint32_t count) {
    if (count > kMaxTransfer) return abi::kErrInval;
    if (t.protect) return abi::kErrPerm;
    t.wrote = false;
    t.end_of_data = t.filemark_next = false;
    const Reply r = simple(exec, kOpWriteFilemarks, 0u, count);
    if (r.good || (r.eom && (r.key == 0u || r.key == kKeyRecovered))) return abi::kErrOk;
    if (r.key == kKeyDataProtect) return abi::kErrPerm;
    return r.key == kKeyVolumeOverflow ? static_cast<int32_t>(abi::kErrNoMem) : static_cast<int32_t>(abi::kErrIo);
}

struct Position {
    bool     known = false;
    bool     at_start = false, at_end = false;
    uint32_t block = 0; // records and filemarks from the start of the tape
};

template <typename Exec>
Position position(Exec& exec) {
    Position p{};
    uint8_t data[20]{};
    const uint8_t cdb[10] = {kOpReadPosition};
    if (!exec(cdb, 10u, ScsiDir::kIn, data, sizeof(data)).good) return p;
    p.known = (data[0] & 0x04u) == 0u;
    p.at_start = (data[0] & 0x80u) != 0u;
    p.at_end = (data[0] & 0x40u) != 0u;
    p.block = abi::rd_be32(data + 4);
    return p;
}

// The end of a use: a filemark after what was written, then back to the start if asked.
template <typename Exec>
int32_t close(Exec& exec, Tape& t, bool rewind) {
    if (rewind) return move(exec, t, Move::kRewind);
    return finish(exec, t) ? abi::kErrOk : static_cast<int32_t>(abi::kErrIo);
}

} // namespace blk::scsi::ssc
