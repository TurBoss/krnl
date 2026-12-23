// vrtl: the VirtIO disk, on an image or block device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio.h"

#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

VirtioBlk::VirtioBlk(Vm& vm, int fd, uint64_t bytes, bool read_only)
    : VirtioDevice(vm, {kVirtioPciVendor, kVirtioPciBlk, kVirtioIdBlk, 0x01, 0x00}, kVirtioBlkFSegMax | kVirtioBlkFFlush | (read_only ? kVirtioBlkFReadOnly : 0u), 1), _fd(fd), _read_only(read_only) {
    _config.capacity = bytes / kVirtioBlkSector;
    _config.seg_max = Virtqueue::kSize - 2u; // header and status
}

VirtioBlk::~VirtioBlk() { close(_fd); }

VirtioBlk* VirtioBlk::open(Vm& vm, const char* path, bool read_only) {
    const int fd = ::open(path, read_only ? O_RDONLY : O_RDWR);
    const off_t bytes = fd >= 0 ? lseek(fd, 0, SEEK_END) : -1;
    if (bytes >= static_cast<off_t>(kVirtioBlkSector)) return new VirtioBlk(vm, fd, static_cast<uint64_t>(bytes), read_only);
    fprintf(stderr, "vrtl: cannot use %s as a disk: %s\n", path, bytes < 0 ? strerror(errno) : "it is empty");
    if (fd >= 0) close(fd);
    return nullptr;
}

uint8_t VirtioBlk::request(Chain& chain, size_t& written) {
    VirtioBlkReqHdr h{};
    if (chain.read(0, &h, sizeof(h)) != sizeof(h)) return kVirtioBlkIoError;
    const bool in = h.type == kVirtioBlkTIn;
    if (in || h.type == kVirtioBlkTOut) {
        const size_t n = in ? chain.writable() - 1u : chain.readable() - sizeof(h);
        if (n % kVirtioBlkSector || h.sector > _config.capacity || n / kVirtioBlkSector > _config.capacity - h.sector || (!in && _read_only)) return kVirtioBlkIoError;
        off_t at = static_cast<off_t>(h.sector * kVirtioBlkSector);
        const bool ok = chain.each(in, in ? 0 : sizeof(h), n, [&](uint8_t* data, size_t part) {
            for (ssize_t done = 0; part; data += done, part -= static_cast<size_t>(done), at += done) {
                done = in ? pread(_fd, data, part, at) : pwrite(_fd, data, part, at);
                if (done <= 0) return false;
            }
            return true;
        });
        if (in && ok) written = n;
        return ok ? kVirtioBlkOk : kVirtioBlkIoError;
    }
    if (h.type == kVirtioBlkTFlush) return fsync(_fd) == 0 ? kVirtioBlkOk : kVirtioBlkIoError;
    if (h.type == kVirtioBlkTGetId) {
        const char id[kVirtioBlkIdBytes] = "vrtl";
        written = chain.write(0, id, chain.writable() - 1u < sizeof(id) ? chain.writable() - 1u : sizeof(id));
        return kVirtioBlkOk;
    }
    return kVirtioBlkUnsupported;
}

void VirtioBlk::notify(uint32_t) {
    bool any = false;
    while (running() && queue(0).pop(_vm, _chain)) {
        size_t written = 0;
        if (_chain.writable()) { // the last byte takes the status
            const uint8_t status = request(_chain, written);
            _chain.write(_chain.writable() - 1u, &status, sizeof(status));
            ++written;
        }
        complete(0, _chain, written);
        any = true;
    }
    if (any) interrupt(0);
}

} // namespace vrtl
