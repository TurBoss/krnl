// Intel 82077 / NEC uPD765 floppy disk controller block driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "common/mem.h"
#include "drivers/floppy/fdc.h"
#include "usr/usr.h"

// The registers and the data transfer are those of the machine (FdcBus). The drive is a slot of the block
// server: data rate, sector size, sides, sectors per track and double stepping are found out from each disk.

namespace blk {
namespace {

constexpr uint8_t kRegDor = 2u, kRegMsr = 4u, kRegFifo = 5u, kRegDir = 7u, kRegCcr = 7u;

constexpr uint8_t kMsrRqm = 0x80u, kMsrDio = 0x40u, kMsrExm = 0x20u;
constexpr uint8_t kDorRun = 0x04u, kDorGate = 0x08u, kDorMotor0 = 0x10u;
constexpr uint8_t kDirChanged = 0x80u;

constexpr uint8_t kCmdSpecify = 0x03u, kCmdDriveStatus = 0x04u, kCmdWrite = 0x05u, kCmdRead = 0x06u;
constexpr uint8_t kCmdRecalibrate = 0x07u, kCmdSenseInt = 0x08u, kCmdReadId = 0x0Au, kCmdSeek = 0x0Fu;
constexpr uint8_t kCmdVersion = 0x10u, kCmdConfigure = 0x13u;
constexpr uint8_t kCmdMfm = 0x40u, kCmdMultiTrack = 0x80u;
constexpr uint8_t kVersionEnhanced = 0x90u;
constexpr uint8_t kConfNoPoll = 0x10u; // FIFO on, no implied seek: the driver steps twice on 40 cylinder disks

constexpr uint8_t kSt0Code = 0xC0u, kSt0Abnormal = 0x40u, kSt0Invalid = 0x80u, kSt0SeekEnd = 0x20u;
constexpr uint8_t kSt1EndOfCyl = 0x80u, kSt1NotWritable = 0x02u;
constexpr uint8_t kSt3Protected = 0x40u;

constexpr uint16_t kRateKbps[] = {500u, 300u, 250u, 1000u}; // by the value of CCR
constexpr uint8_t  kRateOrder[] = {0u, 2u, 1u, 3u};
constexpr uint8_t  kMinSizeCode = 2u, kMaxSizeCode = 5u; // 512 to 4096 bytes, as the block server takes
constexpr uint32_t kIdOverhead = 62u; // bytes of ID field, gaps and marks around the data of an MFM sector

constexpr uint8_t  kNoCyl = 0xFFu;
constexpr uint32_t kByteMs = 250u, kResetMs = 50u, kSeekMs = 3000u, kXferMs = 3000u;
constexpr uint32_t kSpinUpMs = 400u;
constexpr uint64_t kIdleUs = 3000000u;
constexpr uint32_t kHeadUnloadMs = 240u, kHeadLoadMs = 20u; // at any data rate, as the firmware of the MAGIC Station II

struct Floppy {
    BlkDev   base{};
    FdcBus*  bus = nullptr;
    uint8_t  drive = 0;
    uint8_t  cur_cyl = kNoCyl; // of the drive
    uint8_t  rate = 0;
    uint8_t  size_code = 2u;
    uint8_t  step = 1u; // steps of the drive per cylinder of the disk
    uint8_t  heads = 0, spt = 0;
    bool     motor_on = false;
    bool     spin_due = false;
    bool     changed = false;    // the disk was taken out
    bool     unreadable = false; // the disk in the drive has no format that the driver reads
    bool     look = true;        // the empty drive is asked for a disk: at the start, at an open, after a change
    uint64_t last_use = 0;
};

inline Floppy& of(BlkDev* dev) { return *reinterpret_cast<Floppy*>(dev); }
inline uint8_t rd(Floppy& f, uint8_t reg) { return f.bus->rd(f.bus, reg); }
inline void wr(Floppy& f, uint8_t reg, uint8_t v) { f.bus->wr(f.bus, reg, v); }

bool put(Floppy& f, abi::IoRing& ring, uint8_t v) {
    if (!wait_done(ring, nullptr, kByteMs, [&] { return (rd(f, kRegMsr) & (kMsrRqm | kMsrDio)) == kMsrRqm; })) return false;
    wr(f, kRegFifo, v);
    return true;
}

bool get(Floppy& f, abi::IoRing& ring, uint8_t* out) {
    const uint8_t both = kMsrRqm | kMsrDio;
    if (!wait_done(ring, nullptr, kByteMs, [&] { return (rd(f, kRegMsr) & both) == both; })) return false;
    *out = rd(f, kRegFifo);
    return true;
}

template <size_t N>
bool command(Floppy& f, abi::IoRing& ring, const uint8_t (&bytes)[N]) {
    for (uint8_t b : bytes) if (!put(f, ring, b)) return false;
    return true;
}

template <size_t N>
bool result(Floppy& f, abi::IoRing& ring, uint8_t (&out)[N]) {
    for (uint8_t& b : out) if (!get(f, ring, &b)) return false;
    return true;
}

void set_dor(Floppy& f) {
    wr(f, kRegDor, static_cast<uint8_t>(kDorRun | (f.bus->dma_bytes ? kDorGate : 0u) | f.drive |
                                        (f.motor_on ? kDorMotor0 << f.drive : 0u)));
}

void motor(Floppy& f, bool on) {
    if (f.motor_on == on) return;
    f.motor_on = on;
    f.spin_due = on;
    f.last_use = 0;
    set_dor(f);
}

void spin_up(Floppy& f, abi::IoRing& ring) {
    motor(f, true);
    if (f.spin_due) usr::sleep_ms(ring, kSpinUpMs);
    f.spin_due = false;
}

// The drive has to be selected, which the motor bit does.
bool disk_changed(Floppy& f) {
    if (rd(f, kRegDir) & kDirChanged) f.changed = true;
    return f.changed;
}

// The times of SPECIFY count in units of the data rate.
bool set_rate(Floppy& f, abi::IoRing& ring, uint8_t rate) {
    const uint32_t kbps = kRateKbps[rate];
    uint32_t steps = (f.bus->step_ms * kbps + 499u) / 500u;
    if (steps > 16u) steps = 16u;
    uint32_t unload = (kHeadUnloadMs * kbps / 500u + 15u) / 16u;
    if (unload > 15u) unload = 15u;
    uint32_t load = (kHeadLoadMs * kbps / 500u + 1u) / 2u;
    if (load > 127u) load = 127u;
    f.rate = rate;
    wr(f, kRegCcr, rate);
    const uint8_t cmd[] = {kCmdSpecify, static_cast<uint8_t>(((16u - steps) & 15u) << 4 | unload),
                           static_cast<uint8_t>(load << 1 | (f.bus->dma_bytes ? 0u : 1u))};
    return command(f, ring, cmd);
}

// Sleeps until the interrupt, or shortly without one; true if it came.
bool pause(Floppy& f, abi::IoRing& ring) {
    IrqLine& irq = f.base.irq;
    if (!irq.usable()) {
        usr::sleep_ms(ring, 1u);
        return false;
    }
    const abi::Sqe wait = usr::make_sqe(abi::OpCode::kIrqWait, irq.id, 0, 0, 20u, 0);
    int32_t r;
    while ((r = usr::ring_call(ring, wait)) == abi::kErrAgain) {}
    if (r > 0) ++irq.wakeups;
    if (r < 0) irq.missed = ~0u;
    return r > 0;
}

// SENSE INTERRUPT STATUS once a seek, a recalibration or the reset has ended; the controller answers
// "invalid" as long as none has.
bool sense(Floppy& f, abi::IoRing& ring, uint32_t ms, uint8_t* st0, uint8_t* pcn) {
    Deadline limit(ring, ms);
    for (;;) {
        const bool woken = pause(f, ring);
        if (!put(f, ring, kCmdSenseInt) || !get(f, ring, st0)) return false;
        if (*st0 != kSt0Invalid) {
            IrqLine& irq = f.base.irq;
            if (irq.usable()) irq.missed = woken ? 0u : irq.missed + 1u;
            return get(f, ring, pcn);
        }
        if (limit.passed()) return false;
        usr::still_working(ring);
    }
}

bool recalibrate(Floppy& f, abi::IoRing& ring) {
    f.cur_cyl = kNoCyl;
    // one command steps 77 or 79 times at most, a drive of 80 cylinders may need a second
    for (int attempt = 0; attempt < 2; ++attempt) {
        const uint8_t cmd[] = {kCmdRecalibrate, f.drive};
        uint8_t st0 = 0, pcn = 0;
        if (!command(f, ring, cmd) || !sense(f, ring, kSeekMs, &st0, &pcn)) return false;
        if ((st0 & (kSt0Code | kSt0SeekEnd)) == kSt0SeekEnd && pcn == 0u) {
            f.cur_cyl = 0;
            return true;
        }
    }
    return false;
}

bool seek(Floppy& f, abi::IoRing& ring, uint8_t cyl) {
    if (f.cur_cyl == cyl) return true;
    if (f.cur_cyl == kNoCyl && !recalibrate(f, ring)) return false;
    const uint8_t cmd[] = {kCmdSeek, f.drive, cyl};
    uint8_t st0 = 0, pcn = 0;
    f.cur_cyl = kNoCyl;
    if (!command(f, ring, cmd) || !sense(f, ring, kSeekMs, &st0, &pcn)) return false;
    if ((st0 & (kSt0Code | kSt0SeekEnd)) != kSt0SeekEnd || pcn != cyl) return false;
    f.cur_cyl = cyl;
    return true;
}

// Leaves the motor on and the heads on cylinder 0; false without the controller or the drive.
bool reset(Floppy& f, abi::IoRing& ring) {
    wr(f, kRegDor, 0);
    f.motor_on = false;
    f.cur_cyl = kNoCyl;
    usr::sleep_ms(ring, 2u);
    set_dor(f);
    // with drive polling on, the reset ends with an interrupt for each of the four drives
    for (int i = 0; i < 4; ++i) {
        uint8_t st0 = 0, pcn = 0;
        if (!sense(f, ring, kResetMs, &st0, &pcn)) break;
    }
    uint8_t version = 0;
    if (!put(f, ring, kCmdVersion) || !get(f, ring, &version)) return false;
    if (version == kVersionEnhanced) {
        const uint8_t threshold = f.bus->fifo_threshold ? f.bus->fifo_threshold : 1u;
        const uint8_t cmd[] = {kCmdConfigure, 0, static_cast<uint8_t>(kConfNoPoll | ((threshold - 1u) & 15u)), 0};
        if (!command(f, ring, cmd)) return false;
    }
    if (!set_rate(f, ring, f.rate)) return false;
    motor(f, true);
    return recalibrate(f, ring);
}

// Data phase without DMA: the bytes pass the FIFO until the controller enters the result phase.
bool fifo_transfer(Floppy& f, abi::IoRing& ring, bool write, uint8_t* data, uint32_t bytes, uint32_t* moved) {
    Deadline limit(ring, kXferMs);
    uint32_t idle = 0;
    for (;;) {
        const uint8_t msr = rd(f, kRegMsr);
        if (!(msr & kMsrRqm)) {
            cpu_relax();
            if ((++idle & 0xFFFu) == 0u && limit.passed()) return false;
            continue;
        }
        if (!(msr & kMsrExm)) return true;
        const bool room = data && *moved < bytes;
        if (write) {
            wr(f, kRegFifo, room ? data[*moved] : 0u);
        } else {
            const uint8_t v = rd(f, kRegFifo);
            if (room) data[*moved] = v;
        }
        ++*moved;
        idle = 0;
    }
}

bool await_result(Floppy& f, abi::IoRing& ring) {
    const uint8_t both = kMsrRqm | kMsrDio;
    return wait_done(ring, &f.base.irq, kXferMs, [&] { return (rd(f, kRegMsr) & both) == both; });
}

struct Span {
    uint8_t cyl, head, sec; // sec counts from 1
    uint8_t last;           // sector that ends the transfer where no terminal count does
    bool    both_sides;
};

// One READ DATA or WRITE DATA. `moved` counts the bytes that passed; a read without `data` drops them.
// False if the controller did not complete the command: it has been reset then.
bool transfer(Floppy& f, abi::IoRing& ring, bool write, const Span& at, uint8_t* data, uint32_t bytes,
              uint32_t* moved, uint8_t (&st)[7]) {
    FdcBus& bus = *f.bus;
    *moved = 0;
    if (!seek(f, ring, static_cast<uint8_t>(at.cyl * f.step))) {
        (void)reset(f, ring);
        return false;
    }
    if (bus.dma_bytes) bus.dma_start(&bus, write, data, bytes);
    const uint8_t gap = f.spt >= 15u ? 0x1Bu : 0x2Au;
    const uint8_t cmd[] = {static_cast<uint8_t>((write ? kCmdWrite : kCmdRead) | kCmdMfm | (at.both_sides ? kCmdMultiTrack : 0u)),
                           static_cast<uint8_t>(at.head << 2 | f.drive), at.cyl, at.head, at.sec, f.size_code, at.last, gap, 0xFFu};
    bool done = command(f, ring, cmd);
    if (done) done = bus.dma_bytes ? await_result(f, ring) : fifo_transfer(f, ring, write, data, bytes, moved);
    if (bus.dma_bytes) *moved = bus.dma_end(&bus, write, data, bytes);
    if (done) done = result(f, ring, st);
    if (!done) (void)reset(f, ring);
    return done;
}

// Without a terminal count the command runs into the end of the track, which is its normal end then.
bool completed(const Floppy& f, const uint8_t (&st)[7]) {
    if ((st[0] & kSt0Code) == 0u) return true;
    return !f.bus->dma_bytes && (st[0] & kSt0Code) == kSt0Abnormal && st[1] == kSt1EndOfCyl && st[2] == 0u;
}

bool read_id(Floppy& f, abi::IoRing& ring, uint8_t head, uint8_t (&id)[4]) {
    const uint8_t cmd[] = {static_cast<uint8_t>(kCmdReadId | kCmdMfm), static_cast<uint8_t>(head << 2 | f.drive)};
    uint8_t st[7]{};
    if (!command(f, ring, cmd) || !await_result(f, ring) || !result(f, ring, st)) {
        (void)reset(f, ring);
        return false;
    }
    for (int i = 0; i < 4; ++i) id[i] = st[3 + i];
    return (st[0] & kSt0Code) == 0u;
}

bool sector_exists(Floppy& f, abi::IoRing& ring, uint8_t sec) {
    uint32_t moved = 0;
    uint8_t st[7]{};
    const Span at{0, 0, sec, sec, false};
    const uint32_t bytes = 128u << f.size_code;
    return transfer(f, ring, false, at, nullptr, bytes, &moved, st) && completed(f, st) && moved >= bytes;
}

bool rw(Floppy& f, abi::IoRing& ring, bool write, uint64_t lba, uint8_t* buf, size_t len) {
    const uint32_t ss = f.base.sector_size;
    if (!buf || !len || len % ss || f.changed || !f.spt) return false;
    spin_up(f, ring);
    if (disk_changed(f)) return false;
    const uint32_t dma_bytes = f.bus->dma_bytes;
    const uint32_t per_cyl = static_cast<uint32_t>(f.heads) * f.spt;
    while (len) {
        if (lba >= f.base.sectors) return false;
        const uint32_t in_cyl = static_cast<uint32_t>(lba % per_cyl), sec0 = in_cyl % f.spt;
        // DMA ends a transfer anywhere, also on the second side; the FIFO only at a sector named in the command
        uint32_t n = dma_bytes ? per_cyl - in_cyl : f.spt - sec0;
        if (n > len / ss) n = static_cast<uint32_t>(len / ss);
        if (dma_bytes && n > dma_bytes / ss) n = dma_bytes / ss;
        const uint32_t bytes = n * ss;
        const Span at{static_cast<uint8_t>(lba / per_cyl), static_cast<uint8_t>(in_cyl / f.spt), static_cast<uint8_t>(sec0 + 1u),
                      static_cast<uint8_t>(dma_bytes ? f.spt : sec0 + n), dma_bytes != 0u && f.heads == 2u};
        bool ok = false;
        for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
            if (attempt && (disk_changed(f) || !recalibrate(f, ring))) break;
            uint32_t moved = 0;
            uint8_t st[7]{};
            if (!transfer(f, ring, write, at, buf, bytes, &moved, st)) continue;
            if (st[1] & kSt1NotWritable) return false;
            ok = completed(f, st) && moved >= bytes;
        }
        if (!ok) return false;
        lba += n;
        buf += bytes;
        len -= bytes;
    }
    f.last_use = usr::clock_us(ring);
    return true;
}

bool floppy_read(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out, size_t len) {
    return rw(of(self), ring, false, sector, reinterpret_cast<uint8_t*>(out), len);
}

bool floppy_write(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in, size_t len) {
    return rw(of(self), ring, true, sector, const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(in)), len);
}

// Examines the disk in the drive: the data rate and sector size of an ID field, then the layout.
bool identify(Floppy& f, abi::IoRing& ring) {
    spin_up(f, ring);
    if (!recalibrate(f, ring)) return false;
    f.step = 1u;
    uint8_t id[4]{};
    bool found = false;
    for (uint8_t rate : kRateOrder) {
        if (!set_rate(f, ring, rate)) return false;
        if ((found = read_id(f, ring, 0, id))) break;
    }
    if (!found || id[3] < kMinSizeCode || id[3] > kMaxSizeCode) return false;
    f.size_code = id[3];
    const uint32_t ss = 128u << f.size_code;

    // a disk of 40 cylinders in a drive of 80 has its cylinder 1 two steps in
    uint8_t inner[4]{}, side[4]{};
    if (seek(f, ring, 2u) && read_id(f, ring, 0, inner) && inner[0] == 1u) f.step = 2u;
    if (!seek(f, ring, 0)) return false;
    f.heads = read_id(f, ring, 1u, side) && side[1] == 1u ? 2u : 1u;

    // the sectors of a track are numbered from 1: the last one that exists, searched below what fits at this rate
    const uint32_t track_bytes = kRateKbps[f.rate] * 1000u / 8u / 5u;
    uint32_t lo = 1u, hi = track_bytes / (ss + kIdOverhead) + 2u;
    f.spt = 1u; // selects the gap length of the search
    if (!sector_exists(f, ring, 1u)) return false;
    while (hi - lo > 1u) {
        const uint32_t mid = (lo + hi) / 2u;
        if (sector_exists(f, ring, static_cast<uint8_t>(mid))) lo = mid;
        else hi = mid;
        if (disk_changed(f)) return false;
    }
    f.spt = static_cast<uint8_t>(lo);

    const uint8_t cmd[] = {kCmdDriveStatus, f.drive};
    uint8_t st3 = 0;
    if (!command(f, ring, cmd) || !get(f, ring, &st3)) return false;
    const bool read_only = (st3 & kSt3Protected) != 0u;

    const uint32_t cyls = f.bus->cylinders / f.step, per_cyl = static_cast<uint32_t>(f.heads) * f.spt;
    const uint32_t most = f.bus->dma_bytes ? f.bus->dma_bytes / ss : f.spt;
    f.base.sector_size = ss;
    f.base.sectors = static_cast<uint64_t>(cyls) * per_cyl;
    f.base.max_copy_bytes = (most && most < per_cyl ? most : per_cyl) * ss;
    f.base.max_dma_bytes = ss;
    f.base.write_sector = read_only ? nullptr : floppy_write;
    usr::KlogLine(ring).s("floppy: ").u(static_cast<uint32_t>(f.base.sectors * ss / 1024u)).s(" KB, ").u(cyls).s(" cylinders, ")
        .u(f.heads).s(" heads, ").u(f.spt).s(" sectors of ").u(ss).s(" B, ").u(kRateKbps[f.rate]).s(" kbit/s")
        .s(read_only ? ", write protected" : "");
    return true;
}

// The signal is only seen with the drive selected, so a look starts the motor; media_ready() stops it.
bool floppy_media_changed(BlkDev* self) {
    Floppy& f = of(self);
    motor(f, true);
    return disk_changed(f);
}

bool floppy_media_ready(BlkDev* self, abi::IoRing& ring, bool online) {
    Floppy& f = of(self);
    const uint64_t now = usr::clock_us(ring);
    if (online) {
        if (f.motor_on) {
            if (!f.last_use) f.last_use = now;
            if (!disk_changed(f) && now - f.last_use >= kIdleUs) motor(f, false);
        }
        if (!f.changed) return true;
        motor(f, false);
        f.look = true;
        return false;
    }
    if (!f.look) return false;
    f.look = false;
    motor(f, true);
    bool present = !(rd(f, kRegDir) & kDirChanged);
    if (!present) {
        // the drive drops the signal at a step with a disk in it
        f.unreadable = false;
        if (seek(f, ring, f.cur_cyl == 0u ? 1u : 0u)) present = !(rd(f, kRegDir) & kDirChanged);
        else (void)reset(f, ring);
    }
    if (present && !f.unreadable) {
        f.changed = false;
        if (identify(f, ring) && !disk_changed(f)) {
            f.last_use = usr::clock_us(ring);
            return true;
        }
        f.unreadable = !f.changed;
        if (f.unreadable) usr::KlogLine(ring).s("floppy: no format found on the disk");
        f.changed = true;
    }
    motor(f, false);
    return false;
}

void floppy_media_look(BlkDev* self, abi::IoRing&) { of(self).look = true; }

void floppy_release(BlkDev* self, abi::IoRing& ring) {
    Floppy& f = of(self);
    if (f.bus) {
        if (f.bus->rd) motor(f, false);
        if (f.bus->release) f.bus->release(f.bus, ring);
    }
    usr::destroy(&f);
}

} // namespace

BlkDev* attach_floppy(abi::IoRing& ring, FdcBus* bus, uint8_t drive) {
    usr::init_heap(&ring);
    Floppy* f = usr::make<Floppy>();
    if (!f) {
        if (bus->release) bus->release(bus, ring);
        return nullptr;
    }
    f->bus = bus;
    f->drive = drive & 3u;
    f->changed = true;
    f->base.name = "floppy";
    f->base.dma32 = true;
    f->base.read_sector = floppy_read;
    f->base.media_changed = floppy_media_changed;
    f->base.media_ready = floppy_media_ready;
    f->base.media_look = floppy_media_look;
    f->base.release = floppy_release;
    // without DMA the controller interrupts for every byte of the data phase
    if (bus->dma_bytes) f->base.irq.claim(ring, bus->irq);
    if (!reset(*f, ring)) {
        floppy_release(&f->base, ring);
        return nullptr;
    }
    motor(*f, false);
    usr::KlogLine(ring).s("floppy: drive ").u(f->drive).s(bus->dma_bytes ? ", DMA" : ", FIFO transfers")
        .s(f->base.irq.id ? "" : ", polled");
    return &f->base;
}

} // namespace blk
