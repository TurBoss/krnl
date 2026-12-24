// RAID1 and RAID5 with a missing disk: which legs have the data, what is recorded about it on disk, and their resynchronization
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "common/vec.h"
#include <stddef.h>
#include <stdint.h>

namespace blk {

constexpr uint32_t kMirrorLog = ~0u; // as a leg: the log of a volume of the type "mirror"

// The disks below, as the volume maps them. Offsets are in bytes from the start of the image or of the metadata of a leg.
class RaidLegs {
public:
    virtual bool data(abi::IoRing&, uint32_t, bool, uint64_t, uint8_t*, size_t) { return false; }
    virtual bool meta(abi::IoRing&, uint32_t, bool, uint64_t, uint8_t*, size_t) { return false; }
    virtual bool sync(abi::IoRing&, uint32_t) { return false; }
    // For "mirror": the metadata of the volume group says from now on that the disks of these legs, or of the log, are missing.
    virtual bool give_up(abi::IoRing&, uint64_t, bool) { return false; }

protected:
    ~RaidLegs() = default;
};

enum class RaidRecord : uint8_t {
    None,      // nothing can be recorded: read only
    DmRaid,    // superblock and write-intent bitmap on each leg, as Linux dm-raid has them
    MirrorLog, // log of dm-mirror with a bit for each clean region
    CoreLog,   // the same in memory: all is copied anew after each start
};

struct RaidShape {
    uint32_t   level = 1;       // 1 or 5
    uint32_t   layout = 0;      // of level 5, numbers as in Linux
    uint32_t   legs = 0;
    uint32_t   stripe = 0;      // bytes
    uint64_t   leg_bytes = 0;
    uint64_t   region = 0;      // bytes for each bit of the log; the bitmap of dm-raid has its own number
    uint64_t   meta_bytes = 0;  // of the metadata of a leg, or of the log
    RaidRecord record = RaidRecord::None;
    const char* name = "";
};

class RaidSet {
public:
    enum class Leg : uint8_t {
        Missing, // not there, or it has failed
        Stale,   // there, and gets what is written, but its data is old until it has been copied
        InSync,
    };

    // `present` are the legs whose disks are there, `rebuild` those that never had the data, `given_up` those that the volume group calls
    // missing. Null, or the reason why the volume cannot be used.
    const char* start(abi::IoRing& ring, RaidLegs* io, const RaidShape& shape, uint64_t present, uint64_t rebuild, uint64_t given_up, bool log_there, bool log_given_up);

    bool read(abi::IoRing& ring, uint64_t at, uint8_t* buf, size_t len);
    bool write(abi::IoRing& ring, uint64_t at, const uint8_t* buf, size_t len);

    // Level 1, with transfers of the volume's own: move(leg) reads one leg, or writes each.
    template <class Move> bool mirrored(abi::IoRing& ring, bool is_write, uint64_t at, size_t len, Move move) {
        if (!is_write) {
            uint64_t bad = 0;
            for (uint32_t i = 0; i < shape_.legs; ++i) {
                const uint32_t leg = i == 0 ? primary_ : i <= primary_ ? i - 1u : i;
                if (!readable(leg, at, len)) continue;
                if (!move(leg)) {
                    bad |= bit(leg);
                    continue;
                }
                for (uint32_t b = 0; bad; bad &= ~bit(b), ++b) if (bad & bit(b)) mend(ring, b, at, len);
                return true;
            }
            return false;
        }
        if (!begin_write(ring, at, len)) return false;
        uint64_t bad = 0;
        uint32_t good = 0;
        for (uint32_t leg = 0; leg < shape_.legs; ++leg) {
            if (legs_[leg] == Leg::Missing) continue;
            if (!move(leg)) bad |= bit(leg);
            else good += legs_[leg] == Leg::InSync;
        }
        if (!good) {
            need(at, len);
            return false;
        }
        for (uint32_t leg = 0; leg < shape_.legs; ++leg) if (bad & bit(leg)) (void)drop(ring, leg, "write error");
        return settle(ring);
    }

    // The same past a buffer. That may fail without a fault of the disk: the caller repeats all of it with mirrored(), which judges the legs.
    template <class Move> bool mirrored_direct(abi::IoRing& ring, bool is_write, uint64_t at, size_t len, Move move) {
        if (is_write && !begin_write(ring, at, len)) return false;
        for (uint32_t leg = 0; leg < shape_.legs; ++leg) {
            if (is_write ? legs_[leg] == Leg::Missing : leg != primary_) continue;
            if (move(leg)) continue;
            if (is_write && legs_.size() > 1u) need(at, len);
            return false;
        }
        return is_write || legs_[primary_] == Leg::InSync;
    }

    bool sync(abi::IoRing& ring);
    // Everything is in its place and marked so: before the disks lose their power or go.
    bool quiesce(abi::IoRing& ring) { return clean(ring, true); }

    void gone(abi::IoRing& ring, uint32_t leg);     // its disk was unplugged
    bool record(abi::IoRing& ring);                 // afterwards: at once if a power cut would leave doubts
    void log_gone() { log_there_ = false; }
    void back(abi::IoRing& ring, uint32_t leg);     // its disk is there again
    void log_back(abi::IoRing& ring);
    void check(abi::IoRing& ring);                  // compares and corrects all copies or parity, in the background

    // Work in the background: in how many microseconds there is some, and a piece of it.
    static constexpr uint64_t kNever = ~uint64_t{0};
    uint64_t next_work(uint64_t now_us) const;
    void work(abi::IoRing& ring, uint64_t now_us);

    bool alive() const { return in_sync() + (shape_.level == 5) >= (shape_.level == 5 ? shape_.legs : 1u); }
    bool alive_without(uint64_t legs) const;
    bool read_only() const { return shape_.record == RaidRecord::None; }
    Leg leg(uint32_t i) const { return legs_[i]; }
    uint32_t legs() const { return shape_.legs; }
    bool degraded() const { return in_sync() < shape_.legs; }
    bool syncing() const { return needs_ > blocked_ && can_sync(); }
    bool waits() const { return syncing() && !active_; }
    uint32_t synced_percent() const { return regions_ ? static_cast<uint32_t>((regions_ - needs_) * 100u / regions_) : 100u; }
    // Bytes of each leg where the parity, or which copy is right, is in doubt
    uint64_t doubtful() const { return suspects_ * shape_.region; }

private:
    // Of a region: it has to be copied; copies or parity may be wrong; that cannot be corrected, for now or until the next start.
    // The age is in the bits from kAge on.
    static constexpr uint8_t kNeed = 1, kSuspect = 2, kBlocked = 4, kBroken = 8, kAge = 16;
    enum class Copied { Yes, Unreadable, Dropped };
    static constexpr uint32_t kChunk = 65536, kSuper = 512, kPage = 4096, kSlotHead = 4096;

    static uint64_t bit(uint32_t leg) { return uint64_t{1} << leg; }
    uint32_t in_sync() const;
    uint64_t not_in_sync() const;
    bool can_sync() const;
    bool has_step() const;
    bool to_clean() const { return unclean_ || (dirty_ && !degraded() && shape_.record != RaidRecord::CoreLog); }
    bool readable(uint32_t leg, uint64_t at, size_t len) const;
    bool suspect(uint64_t at, size_t len) const;
    void set_flags(uint64_t region, uint8_t flags);
    void need(uint64_t at, size_t len, uint8_t flags = 0);
    uint64_t region_end(uint64_t region) const;
    void need_all();
    void forget_needs();

    // Records
    bool inverted() const { return shape_.record == RaidRecord::MirrorLog; }
    size_t bits_at() const { return inverted() ? 1024u : 256u; }
    bool is_dirty(uint64_t region) const { return ((file_[bits_at() + region / 8u] >> (region % 8u) & 1u) != 0) != inverted(); }
    void set_dirty(uint64_t region, bool on);
    bool put_bits(abi::IoRing& ring, uint32_t leg, size_t first, size_t last);
    bool put_super(abi::IoRing& ring, uint32_t leg);
    bool put_supers(abi::IoRing& ring);
    bool mark_stale(abi::IoRing& ring);
    bool settle(abi::IoRing& ring);
    bool drop(abi::IoRing& ring, uint32_t leg, const char* why);
    bool begin_write(abi::IoRing& ring, uint64_t at, size_t len);
    bool clean(abi::IoRing& ring, bool all);
    const char* load_dm_raid(abi::IoRing& ring, uint64_t present, uint64_t rebuild);
    const char* load_mirror_log(abi::IoRing& ring, uint64_t given_up, bool log_given_up);
    bool load_super(abi::IoRing& ring, uint32_t leg, uint8_t* super, const char** why);

    // Resynchronization
    bool step(abi::IoRing& ring);
    Copied copy(abi::IoRing& ring, uint64_t at, size_t len);
    bool trust_parity(abi::IoRing& ring, uint64_t at, size_t len);
    bool finish(abi::IoRing& ring);
    bool apart(const uint8_t* super) const;
    void mend(abi::IoRing& ring, uint32_t leg, uint64_t at, size_t len);
    void join(uint32_t leg, bool by_bitmap);

    // Level 5; offsets are those of the legs
    uint32_t parity_leg(uint64_t row) const;
    uint32_t data_leg(uint64_t row, uint32_t column) const;
    bool rebuild(abi::IoRing& ring, uint32_t leg, uint64_t at, uint8_t* out, size_t len, bool with_stale = false);
    bool read5(abi::IoRing& ring, uint32_t leg, uint64_t at, uint8_t* out, size_t len);
    bool write5(abi::IoRing& ring, uint32_t data, uint32_t parity, uint64_t at, const uint8_t* buf, size_t len);
    uint64_t log_start() const;
    uint32_t log_slot() const { return kSlotHead + 2u * chunk5_; }
    bool log_row(abi::IoRing& ring, uint32_t data, uint32_t parity, uint64_t at, const uint8_t* buf, const uint8_t* sum, size_t len);
    bool redo(abi::IoRing& ring);
    const char* replay(abi::IoRing& ring);

    RaidLegs* io_ = nullptr;
    RaidShape shape_{};
    usr::Vec<Leg> legs_{};
    uint32_t primary_ = 0;      // read first, and the source of copies
    uint64_t recorded_ = 0;     // legs that the disks know to be without the data
    uint64_t tried_ = 0;        // legs that some disk may call missing
    uint64_t marked_ = 0;       // legs that know themselves that they are being copied to
    uint64_t whole_copy_ = 0;   // legs for which the bitmap is not enough
    uint64_t joining_ = 0;      // leg that becomes complete right now
    usr::Vec<uint64_t> joined_{}; // number of events at which each leg did so last
    bool log_there_ = false, log_recorded_ = false;

    uint8_t super_[kSuper]{};   // of dm-raid, as all legs have it but for their position
    uint64_t events_ = 0;
    bool bits_pending_ = false; // not all legs have the bitmap as it is here
    bool unclean_ = false;      // the superblocks say that a start needs the bitmap, or the log of rows
    usr::Vec<uint8_t> file_{};  // bitmap or log as on disk
    usr::Vec<uint8_t> flags_{}; // for each region
    uint64_t regions_ = 0, dirty_ = 0, needs_ = 0, blocked_ = 0, suspects_ = 0;
    uint64_t stuck_ = 0;         // regions that are both of the last two

    uint64_t cursor_ = 0, cursor_at_ = 0; // region that is being copied, and how far
    bool active_ = false;       // somebody writes to the volume; before that nothing is changed on the disks
    bool written_ = false;      // since the last look
    uint64_t next_clean_ = 0, next_step_ = 0;

    uint32_t chunk5_ = 0, slots_ = 0; // log of rows, for writes with a missing leg
    bool logging_ = false, redo_ = false;
    uint64_t log_id_ = 0, log_seq_ = 0, log_placed_ = 0;
    usr::Vec<uint8_t> a_{}, b_{}, slot_{};
};

} // namespace blk
