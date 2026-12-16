// Registers that _CPC, _PCT and the PCCT describe: fields in memory, I/O ports, MSRs and platform channels (PCC)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "power/cpu/registers.h"
#include "abi/endian.h"
#include "acpi/core/device.h"

namespace power {

namespace {

// Shared memory of a channel: signature, command and status, then the registers.
constexpr uint32_t kCommand = 4, kStatus = 6, kData = 8;
constexpr uint16_t kReadCmd = 0, kWriteCmd = 1;
constexpr uint64_t kComplete = 1u << 0, kError = 1u << 2;

constexpr uint64_t mask(uint32_t bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

} // namespace

bool Register::pcc() const { return space == acpi::kPcc; }

bool parse_register(const acpi::Reader::Item& i, Register& out) {
    bool found = false;
    if (i.type != abi::kAcpiBuffer || !acpi::each_resource(i.data, i.len, [&](const acpi::Resource& r) {
            if (r.kind != acpi::Resource::Kind::kRegister) return;
            out = {r.space, r.width, r.offset, r.access, r.base}, found = true;
        })) return false;
    return found;
}

bool Registers::raw(uint64_t addr, uint32_t bytes, bool write, uint64_t& v) {
    return a_.unit(a_.ctx, 0, acpi::kSystemMemory, addr, bytes, write, &v);
}

// Units of the access size, or the smallest that holds the field. A unit it fills partly is read before it is written.
bool Registers::field(uint32_t cpu, const Register& r, bool write, uint64_t& v) {
    if (r.space == acpi::kFixedHardware) {
        uint64_t all = v;
        const uint64_t m = mask(r.width) << r.offset;
        if (r.offset + r.width > 64) return false;
        if ((!write || m != ~0ull) && !a_.unit(a_.ctx, cpu, r.space, r.addr, 8, false, &all)) return false;
        if (!write) return v = (all & m) >> r.offset, true;
        all = (all & ~m) | (v << r.offset & m);
        return a_.unit(a_.ctx, cpu, r.space, r.addr, 8, true, &all);
    }
    const bool pcc = r.pcc(), io = r.space == acpi::kSystemIo;
    if (!pcc && !io && r.space != acpi::kSystemMemory) return false;
    const uint32_t most = io ? 4 : 8;
    uint32_t bytes = 1;
    if (!pcc && r.access) {
        if (r.access > 4) return false;
        bytes = 1u << (r.access - 1);
    } else {
        while (bytes < most && bytes * 8 < r.offset + static_cast<uint32_t>(r.width)) bytes *= 2;
    }
    if (bytes > most || r.width > 64) return false;
    const uint32_t unit = bytes * 8, end = r.offset + static_cast<uint32_t>(r.width);
    uint64_t out = 0;
    for (uint32_t at = r.offset / unit * unit; at < end; at += unit) {
        const uint32_t from = r.offset > at ? r.offset - at : 0, to = end - at < unit ? end - at : unit;
        const uint32_t low = at + from - r.offset; // the bit of the value at `from`
        const uint64_t m = mask(to - from) << from, addr = r.addr + at / 8;
        const uint8_t space = pcc ? static_cast<uint8_t>(acpi::kSystemMemory) : r.space;
        uint64_t u = 0;
        if ((!write || m != mask(unit)) && !a_.unit(a_.ctx, cpu, space, addr, bytes, false, &u)) return false;
        if (!write) {
            out |= (u & m) >> from << low;
            continue;
        }
        u = (u & ~m) | (v >> low << from & m);
        if (!a_.unit(a_.ctx, cpu, space, addr, bytes, true, &u)) return false;
    }
    if (!write) v = out;
    return true;
}

// Types 0 to 2 share one layout, and the later ones have another header and registers for the status.
bool Registers::add_channels(const uint8_t* t, size_t len) {
    for (size_t at = 48; at < len;) {
        const uint8_t* const p = t + at;
        if (len - at < 2 || p[1] < 2 || p[1] > len - at) return false;
        Channel c;
        if (p[0] <= 2 && p[1] >= 62) {
            c.base = abi::rd_le64(p + 8), c.len = abi::rd_le64(p + 16);
            c.doorbell = {p[24], p[25], p[26], p[27], abi::rd_le64(p + 28)};
            c.preserve = abi::rd_le64(p + 36), c.ring = abi::rd_le64(p + 44);
            c.latency_us = abi::rd_le32(p + 52), c.per_minute = abi::rd_le32(p + 56), c.turnaround_us = abi::rd_le16(p + 60);
            c.usable = c.base && c.len > kData && c.doorbell.present();
        }
        if (!pcc_.push(c)) return false;
        at += p[1];
    }
    return true;
}

Registers::Channel* Registers::channel(const Register& r) {
    if (r.access >= pcc_.size()) return nullptr;
    Channel& c = pcc_[r.access];
    const uint64_t end = r.addr + (r.offset + static_cast<uint64_t>(r.width) + 7) / 8;
    return c.usable && end <= c.len - kData ? &c : nullptr;
}

// Looks often at first, then less, up to 500 times the latency the platform promises.
bool Registers::own(Channel& c, uint64_t& status) {
    constexpr uint64_t kShortest = 10'000, kLongestNap = 1000;
    const uint64_t limit = c.latency_us * 500ull > kShortest ? c.latency_us * 500ull : kShortest, from = a_.now_us(a_.ctx);
    for (uint64_t nap = 5;; nap = nap * 2 < kLongestNap ? nap * 2 : kLongestNap) {
        const bool late = a_.now_us(a_.ctx) - from > limit;
        if (!raw(c.base + kStatus, 2, false, status)) return false;
        if (status & kComplete) return c.done_at = a_.now_us(a_.ctx), c.owned = true;
        if (late) return false;
        a_.sleep_us(a_.ctx, nap);
    }
}

bool Registers::command(Channel& c, uint16_t cmd) {
    constexpr uint64_t kMinute = 60'000'000;
    uint64_t now = a_.now_us(a_.ctx), v = cmd, status = 0, bell = 0;
    if (c.sent && now - c.done_at < c.turnaround_us) a_.sleep_us(a_.ctx, c.turnaround_us - (now - c.done_at)), now = a_.now_us(a_.ctx);
    if (!c.sent || now - c.minute_at >= kMinute) c.minute_at = now, c.sent = 0;
    if (c.per_minute && c.sent >= c.per_minute) return false;
    ++c.sent;
    c.owned = false;
    if (!raw(c.base + kCommand, 2, true, v) || !raw(c.base + kStatus, 2, true, status)) return false;
    if (c.preserve && !field(0, c.doorbell, false, bell)) return false;
    bell = (bell & c.preserve) | c.ring;
    return field(0, c.doorbell, true, bell) && own(c, status) && !(status & kError);
}

// The platform may hold a channel at first, or still after a command that took too long.
bool Registers::ready(Channel& c) {
    uint64_t status = 0;
    return c.owned || own(c, status);
}

// Has the platform write the values of the registers, after it took what was written to them.
bool Registers::fill(Channel& c) {
    if (c.fresh) return true;
    if (!ready(c) || (c.dirty && !command(c, kWriteCmd))) return false;
    c.dirty = false;
    return c.filled = c.fresh = command(c, kReadCmd);
}

bool Registers::read(uint32_t cpu, const Register& r, uint64_t& v) {
    if (!r.present()) return false;
    if (!r.pcc()) return field(cpu, r, false, v);
    Channel* const c = channel(r);
    if (!c || !fill(*c)) return false;
    Register m = r;
    m.addr += c->base + kData;
    return field(cpu, m, false, v);
}

// The platform takes all registers of the channel with a write command, so they need their values first.
bool Registers::write(uint32_t cpu, const Register& r, uint64_t v) {
    if (!r.present()) return false;
    if (!r.pcc()) return field(cpu, r, true, v);
    Channel* const c = channel(r);
    if (!c || (c->filled ? !ready(*c) : !fill(*c))) return false;
    Register m = r;
    m.addr += c->base + kData;
    if (!field(cpu, m, true, v)) return false;
    return c->dirty = true;
}

bool Registers::commit() {
    bool ok = true;
    for (Channel& c : pcc_) {
        if (!c.dirty) continue;
        if (ready(c) && command(c, kWriteCmd)) c.dirty = false;
        else ok = false;
    }
    return ok;
}

void Registers::refresh() {
    for (Channel& c : pcc_) c.fresh = false;
}

uint64_t Registers::interval_us(const Register& r) const {
    if (!r.pcc() || r.access >= pcc_.size()) return 0;
    const Channel& c = pcc_[r.access];
    const uint64_t rate = c.per_minute ? 60'000'000 / c.per_minute : 0, turn = static_cast<uint64_t>(c.latency_us) + c.turnaround_us;
    return rate > turn ? rate : turn;
}

} // namespace power
