// mkfs.ext2: create an ext2 filesystem on a block device served by blk-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "libc/fcntl.h"
#include "libc/getopt.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/time.h"
#include "libc/unistd.h"
#include "mkfs_ext2.h"

namespace {

constexpr uint32_t kXferBytes = 65536; // blk-srv request and SHM object limit

struct Dev {
    abi::IoRing ring;
    int32_t fd = -1;
    int32_t shm_id = 0;
    uint8_t* shm = nullptr;
};

void usage() {
    fprintf(stderr, "usage: mkfs.ext2 [-b block-size] [-N inodes] [-i bytes-per-inode] [-I inode-size]\n"
                    "                 [-L label] [-m reserved-percent] [-O sparse_super] [-F] [-q] device [blocks]\n"
                    "  blocks: count of filesystem blocks, or a size with K, M, G or T suffix\n");
}

int32_t ring_io(Dev& d, abi::OpCode op, uint64_t off, uint32_t len) {
    abi::Sqe sq = usr::make_sqe(op, static_cast<uint32_t>(d.fd), 0, len, 0, 1);
    sq.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
    sq.aux[0] = static_cast<uint32_t>(d.shm_id);
    sq.offset = 0;
    sq.aux[1] = off;
    int32_t r = abi::kErrAgain;
    while ((r = usr::ring_call(d.ring, sq)) == abi::kErrAgain) {
        usr::ring_call(d.ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 2));
    }
    return r;
}

bool dev_write(void* ctx, uint64_t off, const void* buf, uint32_t len) {
    Dev& d = *static_cast<Dev*>(ctx);
    if (len > kXferBytes || (off & 511u) != 0) return false;
    memcpy(d.shm, buf, len);
    return ring_io(d, abi::OpCode::kWrite, off, len) == static_cast<int32_t>(len);
}

// The kernel picks the VA of a lazy anonymous mapping, which is released again for the SHM window.
bool map_shm(Dev& d) {
    d.shm_id = usr::ring_call(d.ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kXferBytes, 0, 3));
    if (d.shm_id <= 0) return false;
    uint64_t va = 0;
    abi::Sqe mp = usr::make_sqe(abi::OpCode::kMap, 0, 0, kXferBytes, abi::kProtRead | abi::kProtWrite | abi::kMapLazy, 4);
    mp.aux[0] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(d.ring, mp) != 0 || va == 0) return false;
    usr::ring_call(d.ring, usr::make_sqe(abi::OpCode::kUnmap, 0, va, kXferBytes, 0, 5));
    if (usr::ring_call(d.ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(d.shm_id), va, kXferBytes, 0, 6)) != 0) {
        return false;
    }
    d.shm = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
    return true;
}

// Partition sizes come from the "<disk>.parts" listing of blk-srv; whole disks report none.
uint64_t partition_bytes(const char* dev) {
    const size_t n = strlen(dev);
    size_t p = n;
    while (p > 0 && dev[p - 1] >= '0' && dev[p - 1] <= '9') --p;
    if (p == n || p < 2 || dev[p - 1] != 'p' || dev[p - 2] < '0' || dev[p - 2] > '9') return 0;
    char* parts = static_cast<char*>(malloc(p + 6));
    if (!parts) return 0;
    memcpy(parts, dev, p - 1);
    memcpy(parts + p - 1, ".parts", 7);
    const int fd = open(parts, O_RDONLY);
    free(parts);
    if (fd < 0) return 0;
    size_t cap = 1024, len = 0;
    char* txt = static_cast<char*>(malloc(cap + 1));
    for (ssize_t r; txt && (r = read(fd, txt + len, cap - len)) > 0;) {
        len += static_cast<size_t>(r);
        if (len == cap) {
            cap *= 2;
            char* t = static_cast<char*>(realloc(txt, cap + 1));
            if (!t) { free(txt); txt = nullptr; }
            txt = t;
        }
    }
    close(fd);
    if (!txt) return 0;
    txt[len] = '\0';
    uint64_t bytes = 0;
    for (char* line = txt; line && *line;) {
        char* next = strchr(line, '\n');
        if (next) *next++ = '\0';
        const char* sec = strstr(line, " sectors=");
        if (strncmp(line, dev, n) == 0 && line[n] == ' ' && sec) {
            bytes = strtoull(sec + 9, nullptr, 10) * 512u;
            break;
        }
        line = next;
    }
    free(txt);
    return bytes;
}

bool parse_u32(const char* s, uint32_t lo, uint32_t hi, uint32_t* out) {
    char* end = nullptr;
    const unsigned long long v = strtoull(s, &end, 0);
    if (!end || end == s || *end || v < lo || v > hi) return false;
    *out = static_cast<uint32_t>(v);
    return true;
}

// A plain number counts blocks, a K/M/G/T suffix gives the size in bytes.
bool parse_blocks(const char* s, uint32_t block_size, uint64_t* out) {
    char* end = nullptr;
    const unsigned long long v = strtoull(s, &end, 0);
    if (!end || end == s || v == 0) return false;
    if (*end == '\0') {
        *out = v;
        return true;
    }
    if (end[1] != '\0') return false;
    unsigned shift = 0;
    switch (*end) {
    case 'k': case 'K': shift = 10; break;
    case 'm': case 'M': shift = 20; break;
    case 'g': case 'G': shift = 30; break;
    case 't': case 'T': shift = 40; break;
    default: return false;
    }
    if (v > (~0ull >> shift)) return false;
    *out = (v << shift) / block_size;
    return *out != 0;
}

bool read_entropy(uint8_t* out, size_t len) {
    const int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    size_t got = 0;
    for (ssize_t r; got < len && (r = read(fd, out + got, len - got)) > 0;) got += static_cast<size_t>(r);
    close(fd);
    return got == len;
}

void* io_alloc(size_t n) { return malloc(n); }
void io_release(void* p) { free(p); }

} // namespace

extern "C" int main(int argc, char** argv) {
    mkext2::Params p;
    bool force = false, quiet = false;
    const char* blocks_arg = nullptr;
    for (int c; (c = getopt(argc, argv, "b:N:i:I:L:m:O:Fqh")) != -1;) {
        uint32_t v = 0;
        switch (c) {
        case 'b':
            if (!parse_u32(optarg, 1024, 4096, &p.block_size)) { usage(); return 1; }
            break;
        case 'N':
            if (!parse_u32(optarg, 1, 0xFFFFFFFFu, &p.inodes)) { usage(); return 1; }
            break;
        case 'i':
            if (!parse_u32(optarg, 1024, 67108864, &p.bytes_per_inode)) { usage(); return 1; }
            break;
        case 'I':
            if (!parse_u32(optarg, 128, 256, &v)) { usage(); return 1; }
            p.inode_size = static_cast<uint16_t>(v);
            break;
        case 'L':
            if (strlen(optarg) > ext2::kVolumeNameLen) {
                fprintf(stderr, "mkfs.ext2: label longer than %u bytes\n", static_cast<unsigned>(ext2::kVolumeNameLen));
                return 1;
            }
            p.label = optarg;
            break;
        case 'm':
            if (!parse_u32(optarg, 0, 50, &p.reserved_pct)) { usage(); return 1; }
            break;
        case 'O':
            if (strcmp(optarg, "sparse_super") == 0) p.sparse_super = true;
            else if (strcmp(optarg, "^sparse_super") == 0 || strcmp(optarg, "none") == 0) p.sparse_super = false;
            else { fprintf(stderr, "mkfs.ext2: unsupported feature '%s'\n", optarg); return 1; }
            break;
        case 'F': force = true; break;
        case 'q': quiet = true; break;
        default: usage(); return 1;
        }
    }
    if (optind >= argc || argc - optind > 2) {
        usage();
        return 1;
    }
    const char* path = argv[optind];
    if (argc - optind == 2) blocks_arg = argv[optind + 1];
    if (blocks_arg && !parse_blocks(blocks_arg, p.block_size, &p.blocks)) {
        fprintf(stderr, "mkfs.ext2: invalid block count '%s'\n", blocks_arg);
        return 1;
    }

    Dev d;
    usr::ring_init(d.ring);
    if (!map_shm(d)) {
        fprintf(stderr, "mkfs.ext2: cannot map I/O buffer\n");
        return 1;
    }
    // Exclusive: blk-srv refuses while a mounted filesystem holds this or an overlapping disk/partition
    d.fd = usr::p9_open(d.ring, path, abi::kOpenRead | abi::kOpenWrite | abi::kOpenExclusive);
    if (d.fd == abi::kErrBusy) {
        fprintf(stderr, "mkfs.ext2: %s is in use (mounted?), not formatting\n", path);
        return 1;
    }
    if (d.fd < 0) {
        fprintf(stderr, "mkfs.ext2: cannot open %s\n", path);
        return 1;
    }
    p.dev_bytes = partition_bytes(path);

    // Refuse to overwrite an existing ext2 superblock unless forced.
    if (!force && ring_io(d, abi::OpCode::kRead, ext2::kSuperOffset, ext2::kSuperSize) == static_cast<int32_t>(ext2::kSuperSize) &&
        abi::rd_le16(d.shm + ext2::kSbMagic) == ext2::kMagic) {
        fprintf(stderr, "mkfs.ext2: %s contains an ext2 filesystem, use -F to overwrite\n", path);
        return 1;
    }
    if (!read_entropy(p.uuid, sizeof(p.uuid))) {
        fprintf(stderr, "mkfs.ext2: cannot read /dev/urandom for the UUID\n");
        return 1;
    }
    p.now = static_cast<uint32_t>(time(nullptr));

    mkext2::Layout l;
    mkext2::Err e = mkext2::plan(p, l);
    if (e != mkext2::Err::kOk) {
        fprintf(stderr, "mkfs.ext2: %s: %s\n", path, mkext2::err_str(e));
        return 1;
    }
    if (!quiet) {
        printf("%s: %u blocks of %u bytes, %u inodes of %u bytes, %u groups\n"
               "%u blocks and %u inodes per group, %u reserved blocks, features: filetype%s\n",
               path, l.blocks_count, l.block_size, l.inodes_count, static_cast<unsigned>(l.inode_size), l.groups,
               l.blocks_per_group, l.inodes_per_group, l.reserved_blocks, l.sparse_super ? " sparse_super" : "");
    }
    mkext2::Io io;
    io.ctx = &d;
    io.write = dev_write;
    io.alloc = io_alloc;
    io.release = io_release;
    io.max_xfer = kXferBytes;
    e = mkext2::format(p, l, io);
    // A zero length read makes blk-srv write back its cache.
    abi::Sqe sync = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(d.fd), 0, 0, 0, 8);
    sync.flags = abi::kSqeFlagShm;
    sync.aux[0] = static_cast<uint32_t>(d.shm_id);
    while (usr::ring_call(d.ring, sync) == abi::kErrAgain) {}
    usr::ring_call(d.ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(d.fd), 0, 0, 0, 7));
    if (e != mkext2::Err::kOk) {
        fprintf(stderr, "mkfs.ext2: %s: %s\n", path, mkext2::err_str(e));
        return 1;
    }
    return 0;
}
