// Host test of the SCSI tape commands and of the records that blk-srv forms, against a model of a drive
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "scsi/ssc.h"
#include "blk-srv/tape_stream.h"

using namespace blk::scsi;

namespace {

int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failed; } } while (0)

// A drive as SSC describes it: records and filemarks in a row, the end of the data after the last one.
struct Drive {
    struct Item {
        bool mark = false;
        std::string data;
    };
    std::vector<Item> items;
    size_t pos = 0;
    uint32_t block = 0, min_block = 1, max_block = 0x40000;
    bool protect = false, loaded = true;
    int busy = 0, attention = 0;
    size_t room = ~size_t{0}, warn = 0; // bytes that fit, and how many before the end the early warning starts
    int commands = 0;

    size_t used() const {
        size_t n = 0;
        for (size_t i = 0; i < pos && i < items.size(); ++i) n += items[i].data.size();
        return n;
    }

    ssc::Reply check(uint8_t key, uint8_t asc, uint8_t flags = 0, bool valid = false, int32_t info = 0, uint8_t ascq = 0) {
        ScsiCmd c{};
        c.status = kScsiStatusCheckCondition;
        c.sense[0] = static_cast<uint8_t>(0x70u | (valid ? 0x80u : 0u));
        c.sense[2] = static_cast<uint8_t>(key | flags);
        const auto u = static_cast<uint32_t>(info);
        c.sense[3] = static_cast<uint8_t>(u >> 24); c.sense[4] = static_cast<uint8_t>(u >> 16);
        c.sense[5] = static_cast<uint8_t>(u >> 8);  c.sense[6] = static_cast<uint8_t>(u);
        c.sense[7] = 10;
        c.sense[12] = asc;
        c.sense[13] = ascq;
        return ssc::reply_of(c);
    }
    static ssc::Reply good() {
        ScsiCmd c{};
        c.status = kScsiStatusGood;
        return ssc::reply_of(c);
    }

    static constexpr uint8_t kFm = 0x80, kEom = 0x40, kIli = 0x20;

    ssc::Reply operator()(const uint8_t* cdb, uint8_t, ScsiDir, void* buf, uint32_t len) {
        ++commands;
        auto* bytes = static_cast<uint8_t*>(buf);
        const uint32_t count = static_cast<uint32_t>(cdb[2]) << 16 | static_cast<uint32_t>(cdb[3]) << 8 | cdb[4];
        const bool fixed = (cdb[1] & 1u) != 0;
        if (cdb[0] != kScsiOpRequestSense && attention) { --attention; return check(ssc::kKeyUnitAttention, 0x28); }
        if (!loaded && cdb[0] != ssc::kOpLoadUnload) return check(ssc::kKeyNotReady, ssc::kAscNoMedium);
        if (busy) { --busy; return check(ssc::kKeyNotReady, ssc::kAscBecomingReady, 0, false, 0, 1); }
        switch (cdb[0]) {
        case kScsiOpTestUnitReady: return good();
        case ssc::kOpReadLimits:
            bytes[0] = 0; bytes[1] = static_cast<uint8_t>(max_block >> 16); bytes[2] = static_cast<uint8_t>(max_block >> 8);
            bytes[3] = static_cast<uint8_t>(max_block); bytes[4] = static_cast<uint8_t>(min_block >> 8); bytes[5] = static_cast<uint8_t>(min_block);
            return good();
        case ssc::kOpModeSense6:
            std::memset(bytes, 0, len);
            bytes[0] = 11; bytes[2] = static_cast<uint8_t>(protect ? 0x80 : 0); bytes[3] = 8; bytes[4] = 0x24;
            bytes[9] = static_cast<uint8_t>(block >> 16); bytes[10] = static_cast<uint8_t>(block >> 8); bytes[11] = static_cast<uint8_t>(block);
            return good();
        case ssc::kOpModeSelect6: {
            const uint32_t want = static_cast<uint32_t>(bytes[9]) << 16 | static_cast<uint32_t>(bytes[10]) << 8 | bytes[11];
            if (want ? (want < min_block || want > max_block) : min_block == max_block) return check(0x5, 0x26);
            block = want;
            return good();
        }
        case ssc::kOpRead6: {
            if (fixed != (block != 0)) return check(0x5, 0x24);
            if (!fixed) {
                if (pos >= items.size()) return check(ssc::kKeyBlankCheck, 0x00, 0, true, static_cast<int32_t>(count), 5);
                const Item& it = items[pos++];
                if (it.mark) return check(0, 0x00, kFm, true, static_cast<int32_t>(count), 1);
                std::memcpy(bytes, it.data.data(), it.data.size() < count ? it.data.size() : count);
                if (it.data.size() != count) return check(0, 0x00, kIli, true, static_cast<int32_t>(count) - static_cast<int32_t>(it.data.size()));
                return good();
            }
            for (uint32_t i = 0; i < count; ++i) {
                if (pos >= items.size()) return check(ssc::kKeyBlankCheck, 0x00, 0, true, static_cast<int32_t>(count - i), 5);
                const Item& it = items[pos++];
                if (it.mark) return check(0, 0x00, kFm, true, static_cast<int32_t>(count - i), 1);
                if (it.data.size() != block) return check(0, 0x00, kIli, true, static_cast<int32_t>(count - i));
                std::memcpy(bytes + i * block, it.data.data(), block);
            }
            return good();
        }
        case ssc::kOpWrite6: {
            if (fixed != (block != 0)) return check(0x5, 0x24);
            if (protect) return check(ssc::kKeyDataProtect, 0x27);
            items.resize(pos);
            const uint32_t n = fixed ? count : 1u, each = fixed ? block : count;
            for (uint32_t i = 0; i < n; ++i) {
                if (used() + each > room) return check(ssc::kKeyVolumeOverflow, 0x00, kEom, true, static_cast<int32_t>(fixed ? n - i : count), 2);
                items.push_back(Item{false, std::string(reinterpret_cast<const char*>(bytes) + i * each, each)});
                ++pos;
            }
            if (used() + warn > room) return check(0, 0x00, kEom, true, 0, 2);
            return good();
        }
        case ssc::kOpWriteFilemarks:
            if (protect) return check(ssc::kKeyDataProtect, 0x27);
            items.resize(pos);
            for (uint32_t i = 0; i < count; ++i) items.push_back(Item{true, {}}), ++pos;
            return good();
        case ssc::kOpSpace: {
            int32_t n = static_cast<int32_t>(count << 8) >> 8;
            if (cdb[1] == ssc::kSpaceEndOfData) { pos = items.size(); return good(); }
            const bool marks = cdb[1] == ssc::kSpaceFilemarks;
            for (; n > 0; --n) {
                if (pos >= items.size()) return check(ssc::kKeyBlankCheck, 0x00, 0, true, n, 5);
                const bool mark = items[pos++].mark;
                if (marks && !mark) ++n;
                if (!marks && mark) return check(0, 0x00, kFm, true, n, 1);
            }
            for (; n < 0; ++n) {
                if (pos == 0) return check(0, 0x00, kEom, true, -n, 4);
                const bool mark = items[--pos].mark;
                if (marks && !mark) --n;
                if (!marks && mark) return check(0, 0x00, kFm, true, -n, 1);
            }
            return good();
        }
        case ssc::kOpRewind: pos = 0; return good();
        case ssc::kOpLoadUnload: loaded = (cdb[4] & 1u) != 0; pos = 0; return good();
        case ssc::kOpErase:
            if (protect) return check(ssc::kKeyDataProtect, 0x27);
            items.resize(pos);
            return good();
        case ssc::kOpReadPosition:
            std::memset(bytes, 0, len);
            bytes[0] = static_cast<uint8_t>(pos == 0 ? 0x80 : 0);
            bytes[4] = static_cast<uint8_t>(pos >> 24); bytes[5] = static_cast<uint8_t>(pos >> 16);
            bytes[6] = static_cast<uint8_t>(pos >> 8); bytes[7] = static_cast<uint8_t>(pos);
            return good();
        default: return check(0x5, 0x20);
        }
    }
};

struct Io {
    Drive& drive;
    ssc::Tape& tape;
    int32_t read(char* buf, uint32_t len) { return ssc::read(drive, tape, buf, len); }
    int32_t write(const char* buf, uint32_t len) { return ssc::write(drive, tape, buf, len); }
};

std::string pattern(size_t n, unsigned seed) {
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i) s[i] = static_cast<char>((i * 31u + seed * 7u + (i >> 8)) & 0xFF);
    return s;
}

// As a client does it: pieces of `piece` bytes.
int32_t put(blk::TapeStream& st, Io& io, const std::string& data, uint32_t piece) {
    for (size_t at = 0; at < data.size();) {
        const auto n = static_cast<uint32_t>(data.size() - at < piece ? data.size() - at : piece);
        const int32_t r = st.write(io, data.data() + at, n);
        if (r <= 0) return r;
        at += static_cast<size_t>(r);
    }
    return 0;
}

std::string get(blk::TapeStream& st, Io& io, uint32_t piece) {
    std::string all, buf(piece, '\0');
    for (;;) {
        const int32_t r = st.read(io, buf.data(), piece);
        if (r <= 0) break;
        all.append(buf.data(), static_cast<size_t>(r));
    }
    return all;
}

void test_files(uint32_t fixed_block) {
    Drive drive;
    if (fixed_block) drive.min_block = drive.max_block = drive.block = fixed_block;
    ssc::Tape tape;
    std::vector<char> mem(65536);
    blk::TapeStream st;
    st.data = mem.data();
    st.room = static_cast<uint32_t>(mem.size());
    Io io{drive, tape};

    CHECK(ssc::open(drive, tape) == abi::kErrOk);
    CHECK(tape.block == fixed_block);
    st.begin(0, tape.block);
    CHECK(st.record == (fixed_block ? 10240u / fixed_block * fixed_block : 10240u));
    const std::string a = pattern(25000, 1), b = pattern(700, 2);
    CHECK(put(st, io, a, 2048) == 0);
    CHECK(st.end(io) == abi::kErrOk);
    CHECK(ssc::close(drive, tape, false) == abi::kErrOk);
    const size_t after_a = drive.pos;
    if (!fixed_block) {
        CHECK(drive.items.size() == 4 && drive.items[0].data.size() == 10240 && drive.items[2].data.size() == 4520 && drive.items[3].mark);
    } else {
        CHECK(drive.items.back().mark && drive.items[0].data.size() == fixed_block);
    }

    CHECK(ssc::open(drive, tape) == abi::kErrOk);
    st.begin(0, tape.block);
    CHECK(put(st, io, b, 4096) == 0);
    CHECK(st.end(io) == abi::kErrOk);
    CHECK(ssc::close(drive, tape, true) == abi::kErrOk);
    CHECK(drive.pos == 0 && drive.items.size() > after_a && drive.items.back().mark);

    CHECK(ssc::open(drive, tape) == abi::kErrOk);
    st.begin(0, tape.block);
    std::string back = get(st, io, 4096);
    // blocks of a fixed length are filled up with zeros
    CHECK(back.size() >= a.size() && back.compare(0, a.size(), a) == 0);
    CHECK(fixed_block ? back.size() < a.size() + fixed_block : back.size() == a.size());
    back = get(st, io, 100);
    CHECK(back.size() >= b.size() && back.compare(0, b.size(), b) == 0);
    char one;
    CHECK(st.read(io, &one, 1) == 0); // the end of the data
    CHECK(st.read(io, &one, 1) == 0);
    CHECK(tape.end_of_data);

    CHECK(ssc::space(drive, tape, ssc::kSpaceFilemarks, -2) == abi::kErrOk);
    CHECK(drive.pos == after_a - 1);
    CHECK(ssc::space(drive, tape, ssc::kSpaceFilemarks, 1) == abi::kErrOk);
    st.begin(0, tape.block);
    back = get(st, io, 65536);
    CHECK(back.compare(0, b.size(), b) == 0);
    CHECK(ssc::space(drive, tape, ssc::kSpaceFilemarks, 5) == abi::kErrIo);
    CHECK(ssc::move(drive, tape, ssc::Move::kRewind) == abi::kErrOk);
    const ssc::Position p = ssc::position(drive);
    CHECK(p.known && p.at_start && p.block == 0);
    CHECK(ssc::space(drive, tape, ssc::kSpaceFilemarks, -1) == abi::kErrIo);
}

void test_records() {
    Drive drive;
    ssc::Tape tape;
    CHECK(ssc::open(drive, tape) == abi::kErrOk);
    const std::string r1 = pattern(3000, 3), r2 = pattern(512, 4);
    CHECK(ssc::write(drive, tape, r1.data(), 3000) == 3000);
    CHECK(ssc::write(drive, tape, r2.data(), 512) == 512);
    CHECK(tape.wrote);
    CHECK(ssc::move(drive, tape, ssc::Move::kRewind) == abi::kErrOk); // the filemark goes first
    CHECK(drive.items.size() == 3 && drive.items[2].mark && !tape.wrote);
    char buf[8192];
    CHECK(ssc::read(drive, tape, buf, sizeof(buf)) == 3000 && std::memcmp(buf, r1.data(), 3000) == 0);
    CHECK(ssc::read(drive, tape, buf, 100) == abi::kErrNoMem); // the record is longer, the tape is past it
    CHECK(ssc::read(drive, tape, buf, sizeof(buf)) == 0);      // the filemark
    CHECK(ssc::read(drive, tape, buf, sizeof(buf)) == 0 && tape.end_of_data);
    CHECK(ssc::space(drive, tape, ssc::kSpaceBlocks, -3) == abi::kErrIo); // a filemark is in the way
    CHECK(ssc::write_filemarks(drive, tape, 2) == abi::kErrOk);

    // blocks before a filemark come first, the filemark with the next read
    Drive fixed;
    fixed.min_block = fixed.max_block = fixed.block = 512;
    ssc::Tape ft;
    CHECK(ssc::open(fixed, ft) == abi::kErrOk && ft.block == 512);
    const std::string blocks = pattern(1536, 5);
    CHECK(ssc::write(fixed, ft, blocks.data(), 1536) == 1536);
    CHECK(ssc::write(fixed, ft, blocks.data(), 100) == abi::kErrInval);
    CHECK(ssc::move(fixed, ft, ssc::Move::kRewind) == abi::kErrOk);
    CHECK(ssc::read(fixed, ft, buf, 4096) == 1536 && std::memcmp(buf, blocks.data(), 1536) == 0);
    const int before = fixed.commands;
    CHECK(ssc::read(fixed, ft, buf, 4096) == 0 && fixed.commands == before);
    CHECK(ssc::read(fixed, ft, buf, 4096) == 0 && ft.end_of_data);
}

void test_states() {
    Drive drive;
    ssc::Tape tape;
    drive.loaded = false;
    CHECK(ssc::open(drive, tape) == abi::kErrNoMedium);
    CHECK(ssc::move(drive, tape, ssc::Move::kLoad) == abi::kErrOk);
    drive.busy = 2;
    CHECK(ssc::open(drive, tape) == abi::kErrBusy);
    drive.busy = 0;
    drive.attention = 2; // a new tape is told twice at most before the drive answers
    CHECK(ssc::open(drive, tape) == abi::kErrOk);
    drive.protect = true;
    CHECK(ssc::open(drive, tape) == abi::kErrOk && tape.protect);
    char buf[1024]{};
    CHECK(ssc::write(drive, tape, buf, 1024) == abi::kErrPerm);
    CHECK(ssc::write_filemarks(drive, tape, 1) == abi::kErrPerm);
    CHECK(ssc::move(drive, tape, ssc::Move::kErase) == abi::kErrPerm);
    CHECK(drive.items.empty());

    // the early warning: that record is on the tape, the next write says so once, the one past the end fails
    Drive small;
    small.room = 4096;
    small.warn = 1024;
    ssc::Tape st;
    CHECK(ssc::open(small, st) == abi::kErrOk);
    CHECK(ssc::write(small, st, buf, 1024) == 1024);
    CHECK(ssc::write(small, st, buf, 1024) == 1024);
    CHECK(ssc::write(small, st, buf, 1024) == 1024);
    CHECK(ssc::write(small, st, buf, 1024) == 1024 && st.no_space_next);
    CHECK(ssc::write(small, st, buf, 1024) == abi::kErrNoMem);
    CHECK(ssc::write(small, st, buf, 1024) == abi::kErrNoMem && small.items.size() == 4);
    CHECK(ssc::close(small, st, false) == abi::kErrOk && small.items.size() == 5);

    // the record layer keeps what it could not write and says so again
    Drive tiny;
    tiny.room = 15000;
    ssc::Tape tt;
    std::vector<char> mem(65536);
    blk::TapeStream stream;
    stream.data = mem.data();
    stream.room = 65536;
    Io io{tiny, tt};
    CHECK(ssc::open(tiny, tt) == abi::kErrOk);
    stream.begin(8192, tt.block);
    CHECK(stream.record == 8192);
    const std::string data = pattern(30000, 6);
    CHECK(put(stream, io, data, 2048) == abi::kErrNoMem);
    CHECK(tiny.items.size() == 1 && stream.end(io) == abi::kErrNoMem);
}

} // namespace

int main() {
    test_files(0);
    test_files(512);
    test_files(1024);
    test_records();
    test_states();
    std::printf(g_failed ? "tape-test: %d checks failed\n" : "tape-test: ok\n", g_failed);
    return g_failed ? 1 : 0;
}
