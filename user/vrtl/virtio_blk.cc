// vrtl: the VirtIO disk, on an image or block device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio_blk.h"

#include "abi/ring.h"
#include "common/disk_size.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

namespace {

constexpr uint32_t kMaxClear = 1u << 20; // sectors of one range

// Only a block device can discard: a file has no holes to make. No range at all tells whether the drive does.
bool discard(int fd, const abi::BlkDiscardRange& range) {
    const size_t at = static_cast<size_t>(abi::kBlkDiscard);
    return at == abi::kBlkDiscard && pwrite(fd, &range, sizeof(range), at) >= 0;
}

} // namespace

VirtioBlk::VirtioBlk(Vm& vm, int fd, uint64_t bytes, bool read_only, bool discards, uint32_t queues)
    : VirtioDevice(vm, {kVirtioPciVendor, kVirtioPciBlk, kVirtioIdBlk, 0x01, 0x00}, kVirtioBlkFSegMax | kVirtioBlkFFlush | kVirtioBlkFMultiQueue | (read_only ? kVirtioBlkFReadOnly : kVirtioBlkFWriteZeroes) | (discards ? kVirtioBlkFDiscard : 0u), queues), _fd(fd),
      _read_only(read_only) {
    _config.capacity = bytes / kVirtioBlkSector;
    _config.seg_max = Virtqueue::kMax - 2u; // header and status
    _config.num_queues = static_cast<uint16_t>(queues);
    if (discards) _config.max_discard_sectors = kMaxClear, _config.max_discard_seg = 1, _config.discard_alignment = 1;
    if (!read_only) _config.max_zeroes_sectors = kMaxClear, _config.max_zeroes_seg = 1;
}

VirtioBlk* VirtioBlk::open(Vm& vm, const char* path, bool read_only, uint32_t queues) {
    const int fd = ::open(path, read_only ? O_RDONLY : O_RDWR);
    const bool device = !strncmp(path, "/dev/blk", 8);
    const off_t bytes = fd < 0 ? -1 : device ? static_cast<off_t>(usr::disk_bytes(path)) : lseek(fd, 0, SEEK_END);
    const bool discards = !read_only && device && fd >= 0 && discard(fd, {0, 0});
    if (bytes >= static_cast<off_t>(kVirtioBlkSector)) return new VirtioBlk(vm, fd, static_cast<uint64_t>(bytes), read_only, discards, queues);
    fprintf(stderr, "vrtl: cannot use %s as a disk: %s\n", path, bytes < 0 ? strerror(errno) : device ? "its size is unknown" : "it is empty");
    if (fd >= 0) close(fd);
    return nullptr;
}

void VirtioBlk::start() {
    for (Thread& t : _threads) t.start<VirtioBlk, &VirtioBlk::work>(*this);
}

void VirtioBlk::notify(uint32_t) { _work.signal(1); }

// running() is false: no thread takes another request.
void VirtioBlk::reset() {
    for (uint32_t i = 0; i < queues(); ++i) Guard(queue(i).mutex);
    for (uint32_t busy; (busy = __atomic_load_n(&_busy, __ATOMIC_SEQ_CST)) != 0;) futex_wait(_busy, busy);
}

void VirtioBlk::work() {
    Chain chain;
    for (;;) {
        const uint32_t seen = _work.count();
        bool any = false;
        for (uint32_t i = 0; i < queues(); ++i)
            for (; take(i, chain); any = true) finish(i, chain);
        if (any) continue;
        __atomic_add_fetch(&_idle, 1u, __ATOMIC_SEQ_CST);
        bool waits = false;
        for (uint32_t i = 0; i < queues() && running(); ++i) {
            Guard guard(queue(i).mutex);
            waits |= queue(i).ask(_vm, true);
        }
        if (!waits) _work.wait(seen);
        __atomic_sub_fetch(&_idle, 1u, __ATOMIC_SEQ_CST);
    }
}

bool VirtioBlk::take(uint32_t i, Chain& chain) {
    Virtqueue& q = queue(i);
    Guard guard(q.mutex);
    if (!running() || !q.pop(_vm, chain)) return false;
    __atomic_add_fetch(&_busy, 1u, __ATOMIC_SEQ_CST);
    // Others take the next requests meanwhile; without any the guest need not tell of them.
    if (q.ask(_vm, __atomic_load_n(&_idle, __ATOMIC_SEQ_CST) != 0)) _work.signal(1);
    return true;
}

void VirtioBlk::finish(uint32_t i, Chain& chain) {
    size_t written = 0;
    if (chain.writable()) { // the last byte takes the status
        const uint8_t status = request(chain, written);
        chain.write(chain.writable() - 1u, &status, sizeof(status));
        ++written;
    }
    {
        Guard guard(queue(i).mutex);
        queue(i).push(_vm, chain, written);
        interrupt(i);
    }
    if (__atomic_sub_fetch(&_busy, 1u, __ATOMIC_SEQ_CST) == 0 && !running()) futex_wake(_busy);
}

uint8_t VirtioBlk::transfer(const Chain& chain, bool in, uint64_t sector, size_t from, size_t n) {
    if (n % kVirtioBlkSector || !holds(sector, n) || (!in && _read_only)) return kVirtioBlkIoError;
    off_t at = static_cast<off_t>(sector * kVirtioBlkSector);
    const bool ok = chain.each(in, from, n, [&](uint8_t* data, size_t part) {
        for (ssize_t done = 0; part; data += done, part -= static_cast<size_t>(done), at += done) {
            done = in ? pread(_fd, data, part, at) : pwrite(_fd, data, part, at);
            if (done <= 0) return false;
        }
        return true;
    });
    return ok ? kVirtioBlkOk : kVirtioBlkIoError;
}

uint8_t VirtioBlk::clear(const Chain& chain, bool discard) {
    alignas(4096) static constexpr uint8_t kZeroes[64 * 1024]{};
    VirtioBlkRange r{};
    if (_read_only || !accepted(discard ? kVirtioBlkFDiscard : kVirtioBlkFWriteZeroes)) return kVirtioBlkUnsupported;
    for (size_t at = sizeof(VirtioBlkReqHdr); at < chain.readable(); at += sizeof(r)) {
        if (!chain.get(at, r)) return kVirtioBlkIoError;
        size_t left = static_cast<size_t>(r.sectors) * kVirtioBlkSector;
        if (r.sectors > kMaxClear || !holds(r.sector, left)) return kVirtioBlkIoError;
        uint64_t to = r.sector * kVirtioBlkSector;
        if (discard) {
            if (!vrtl::discard(_fd, {to, left})) return kVirtioBlkIoError;
            continue;
        }
        for (ssize_t done = 0; left; left -= static_cast<size_t>(done), to += static_cast<uint64_t>(done))
            if ((done = pwrite(_fd, kZeroes, left < sizeof(kZeroes) ? left : sizeof(kZeroes), static_cast<size_t>(to))) <= 0) return kVirtioBlkIoError;
    }
    return kVirtioBlkOk;
}

uint8_t VirtioBlk::request(Chain& chain, size_t& written) {
    VirtioBlkReqHdr h{};
    if (!chain.get(0, h)) return kVirtioBlkIoError;
    switch (h.type) {
    case kVirtioBlkTIn: {
        const size_t n = chain.writable() - 1u;
        const uint8_t status = transfer(chain, true, h.sector, 0, n);
        if (status == kVirtioBlkOk) written = n;
        return status;
    }
    case kVirtioBlkTOut: return transfer(chain, false, h.sector, sizeof(h), chain.readable() - sizeof(h));
    case kVirtioBlkTFlush: return fsync(_fd) == 0 ? kVirtioBlkOk : kVirtioBlkIoError;
    case kVirtioBlkTGetId: {
        const char id[kVirtioBlkIdBytes] = "vrtl";
        written = chain.write(0, id, chain.writable() - 1u < sizeof(id) ? chain.writable() - 1u : sizeof(id));
        return kVirtioBlkOk;
    }
    case kVirtioBlkTDiscard: return clear(chain, true);
    case kVirtioBlkTWriteZeroes: return clear(chain, false);
    default: return kVirtioBlkUnsupported;
    }
}

} // namespace vrtl
