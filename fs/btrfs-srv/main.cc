// Copy-on-Write Btrfs filesystem server (single-device; native multi-device Btrfs pools are intentionally unsupported — use LVM2)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "btrfs.h"

#include "abi/ring.h"
#include "common/fs_space.h"
#include "common/klog.h"
#include "common/mount_args.h"
#include "common/open_files.h"
#include "common/ring_client.h"
#include "common/stop.h"

namespace {

#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__) && !defined(__mips__)
constexpr size_t kBlkShmSize = 262144u;
#else
constexpr size_t kBlkShmSize = 65536u;
#endif

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id, uint32_t off = 0, uint32_t len = 0) {
    static usr::ClientShmWindow w{};
    return w.map(ring, shm_id, off, len);
}

struct BlkCtx {
    abi::IoRing* ring = nullptr;
    int32_t      blk_fd = -1;
    uint32_t     blk_shm_id = 0;
    uint8_t*     blk_shm = nullptr;
};

bool blk_read_phys(void* ctx, uint64_t phys_off, uint8_t* out, size_t len) {
    auto* c = static_cast<BlkCtx*>(ctx);
    if (!c || c->blk_fd < 0 || !c->blk_shm) return false;
    size_t done = 0;
    while (done < len) {
        const uint64_t cur = phys_off + done;
        const uint64_t sec_off = cur & ~511ULL;
        const size_t in_sec = static_cast<size_t>(cur & 511ULL);
        const size_t want = len - done;
        size_t read_len = (in_sec + want + 511u) & ~static_cast<size_t>(511u);
        if (read_len > kBlkShmSize) read_len = kBlkShmSize;

        const usr::BlkBatchReq req{false, 0u, sec_off, static_cast<uint32_t>(read_len)};
        if (!usr::blk_batch_io(*c->ring, c->blk_fd, c->blk_shm_id, &req, 1u)) return false;

        size_t take = read_len - in_sec;
        if (take > want) take = want;
        __builtin_memcpy(out + done, c->blk_shm + in_sec, take);
        done += take;
    }
    return true;
}

bool blk_write_phys(void* ctx, uint64_t phys_off, const uint8_t* src, size_t len) {
    auto* c = static_cast<BlkCtx*>(ctx);
    if (!c || c->blk_fd < 0 || !c->blk_shm) return false;
    size_t done = 0;
    while (done < len) {
        const uint64_t cur = phys_off + done;
        const uint64_t sec_off = cur & ~511ULL;
        const size_t in_sec = static_cast<size_t>(cur & 511ULL);
        const size_t want = len - done;
        size_t io_len = (in_sec + want + 511u) & ~static_cast<size_t>(511u);
        if (io_len > kBlkShmSize) io_len = kBlkShmSize;
        size_t take = io_len - in_sec;
        if (take > want) take = want;

        // Preserve unaligned head/tail bytes via RMW when not 512-byte aligned.
        if (in_sec != 0u || (in_sec + take) != io_len) {
            const usr::BlkBatchReq rreq{false, 0u, sec_off, static_cast<uint32_t>(io_len)};
            if (!usr::blk_batch_io(*c->ring, c->blk_fd, c->blk_shm_id, &rreq, 1u)) return false;
        }
        __builtin_memcpy(c->blk_shm + in_sec, src + done, take);
        const usr::BlkBatchReq wreq{true, 0u, sec_off, static_cast<uint32_t>(io_len)};
        if (!usr::blk_batch_io(*c->ring, c->blk_fd, c->blk_shm_id, &wreq, 1u)) return false;
        done += take;
    }
    return true;
}

bool blk_sync(void* ctx) {
    auto* c = static_cast<BlkCtx*>(ctx);
    if (!c || c->blk_fd < 0) return false;
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(c->blk_fd), 0, 0, 0, 302);
    sq.flags = abi::kSqeFlagShm;
    sq.aux[0] = c->blk_shm_id;
    sq.aux[1] = abi::kBlkSyncDrive;
    const int32_t r = usr::call_service(*c->ring, sq);
    return r >= 0 || r == abi::kErrNotImpl;
}

uint64_t blk_now_sec(void* ctx) {
    auto* c = static_cast<BlkCtx*>(ctx);
    if (!c || !c->ring) return 0;
    uint64_t sec = 0;
    uint32_t nsec = 0;
    if (usr::clock_monotonic(*c->ring, &sec, &nsec)) return sec;
    return 0;
}

void blk_log(void* ctx, const char* msg) {
    auto* c = static_cast<BlkCtx*>(ctx);
    if (c && c->ring && msg) usr::KlogLine(*c->ring).s(msg);
}

void skip_mount(const char* mount_at, const char*& sub, size_t& len) {
    const size_t mlen = usr::cstr_len(mount_at);
    if (mlen > 0 && len >= mlen && __builtin_memcmp(sub, mount_at, mlen) == 0 &&
        (len == mlen || sub[mlen] == '/')) {
        sub += mlen;
        len -= mlen;
    }
    while (len > 0 && sub[0] == '/') { ++sub; --len; }
}

bool is_dot_or_dotdot(const char* s, size_t n) {
    return (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.');
}

struct OpenFid {
    bool              used = false;
    bool              is_ctl = false;
    bool              writable = false;
    btrfs::BtrfsInode inode{};
};

usr::OpenFiles<OpenFid> g_fids;
usr::ClientChains g_chains;

void refresh_open_inodes(const btrfs::BtrfsInode& updated) {
    for (size_t i = 0; i < g_fids.size(); ++i) {
        if (g_fids[i].used && !g_fids[i].is_ctl && g_fids[i].inode.ino == updated.ino) {
            g_fids[i].inode = updated;
        }
    }
}

void close_fid(btrfs::BtrfsFs& fs, uint32_t fid) {
    if (!g_fids.open(fid)) return;
    const bool was_writable = g_fids[fid - 1u].writable && !g_fids[fid - 1u].is_ctl;
    g_fids.close(fid);
    if (was_writable && fs.dirty) (void)fs.commit_transaction();
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::init_heap(&ring);
    (void)usr::take_stop_requests(ring);

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kBlkShmSize, 0, 100));
    uint8_t* shm_buf = shm_id > 0
        ? reinterpret_cast<uint8_t*>(usr::shm_map(ring, static_cast<uint32_t>(shm_id), kBlkShmSize))
        : nullptr;

    const usr::MountArgs args(ring);
    const char* const at = args.at ? args.at : "/btrfs";
    const int32_t dev = args.open(ring);
    if (dev < 0 || !shm_buf) usr::exit(ring, 1);

    static BlkCtx blk{};
    blk.ring = &ring;
    blk.blk_fd = dev;
    blk.blk_shm_id = static_cast<uint32_t>(shm_id);
    blk.blk_shm = shm_buf;

    static btrfs::BtrfsFs fs{};
    fs.io = btrfs::BtrfsBlockIo{
        &blk,
        blk_read_phys,
        args.rw ? blk_write_phys : nullptr,
        blk_sync,
        blk_now_sec,
        blk_log,
    };

    if (!fs.probe_and_mount(args.rw)) usr::exit(ring, 1);

    const uint32_t serve_flags = abi::kServePrefix | abi::kServeBatch | abi::kServeFiles |
                                 abi::kServeFsSpace | (fs.read_only ? abi::kServeReadOnly : 0u);
    auto serve = usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(at),
                               static_cast<uint32_t>(usr::cstr_len(at)), serve_flags, 103);
    usr::set_serve_fstype(serve, "btrfs");
    (void)usr::ring_call(ring, serve);

    usr::Vec<char> dir_buf{};
    abi::IpcMsg msg{};
    bool ending = false;

    for (;;) {
        if (usr::stop_requested()) {
            if (fs.dirty) (void)fs.commit_transaction();
            usr::exit(ring, 0);
        }

        abi::Sqe recv_sq = usr::make_sqe(abi::OpCode::kIpcRecv, abi::kIpcRecvAny,
                                         reinterpret_cast<uintptr_t>(&msg), sizeof(msg), 0, 104);
        usr::stop_ends_wait(recv_sq);
        const int32_t r = usr::ring_call(ring, recv_sq);
        if (r <= 0) continue;

        int32_t reply_status = abi::kErrOk;
        abi::Sqe reply_sq = usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0, 0, 105);
        const uint32_t op = msg.op;
        const bool is_linked = (msg.reserved & abi::kIpcFlagLink) != 0;
        const bool use_last_fid = (msg.reserved & abi::kIpcFlagLastFid) != 0;
        usr::ClientChain* ch = (is_linked || use_last_fid) ? g_chains.get(msg.client_id) : nullptr;
        if (use_last_fid) msg.fid = ch ? ch->fid : 0u;

        if (!fs.mounted) {
            reply_status = abi::kErrNoEnt;
        } else if (ch && ch->err < 0) {
            if (op == static_cast<uint32_t>(abi::OpCode::kClose) && use_last_fid &&
                g_fids.open(ch->fid)) {
                close_fid(fs, ch->fid);
                ch->fid = 0;
            }
            reply_status = ch->err;
        } else if (op == static_cast<uint32_t>(abi::OpCode::kOpen)) {
            usr::IpcPathView pv(ring, msg);
            if (!pv.ok()) {
                reply_status = abi::kErrInval;
            } else if (usr::is_fs_space(pv)) {
                reply_status = usr::open_fs_space(msg.file_offset);
            } else {
                const char* sub = pv.data();
                size_t slen = pv.len();
                skip_mount(at, sub, slen);
                if (usr::str_eq(sub, slen, ".ctl")) {
                    const int32_t slot = g_fids.free_slot();
                    if (slot < 0) {
                        reply_status = abi::kErrNoMem;
                    } else {
                        g_fids[slot] = OpenFid{true, true, (msg.file_offset & abi::kOpenWrite) != 0, btrfs::BtrfsInode{}};
                        reply_status = slot + 1;
                    }
                } else {
                    const bool want_write = (msg.file_offset & abi::kOpenWrite) != 0;
                    const bool want_create = (msg.file_offset & abi::kOpenCreate) != 0;
                    const bool want_trunc = (msg.file_offset & abi::kOpenTrunc) != 0;
                    if ((want_write || want_create || want_trunc) && fs.read_only) {
                        reply_status = abi::kErrPerm;
                    } else {
                        btrfs::BtrfsInode ent{};
                        bool found = fs.resolve_path(sub, slen, &ent);
                        const bool existed = found;
                        if (found && abi::must_create(msg.file_offset)) {
                            reply_status = abi::kErrExists;
                        } else {
                            if (!found && want_create) {
                                btrfs::BtrfsInode parent{};
                                const char* leaf = nullptr;
                                size_t llen = 0;
                                if (fs.resolve_parent(sub, slen, &parent, &leaf, &llen) &&
                                    !is_dot_or_dotdot(leaf, llen)) {
                                    found = fs.create_entry(parent.ino, leaf, llen, 0100644u,
                                                            msg.client_uid, 0u, &ent);
                                    if (found && !fs.commit_transaction()) {
                                        found = false;
                                        reply_status = abi::kErrIo;
                                    }
                                }
                            }
                            if (reply_status != abi::kErrOk) {
                                // already set
                            } else if (!found) {
                                reply_status = abi::kErrNoEnt;
                            } else if (want_write && ent.is_dir) {
                                reply_status = abi::kErrPerm;
                            } else {
                                if (existed && !ent.is_dir && want_write && want_trunc) {
                                    if (!fs.truncate_file(ent, 0) || !fs.commit_transaction()) {
                                        reply_status = abi::kErrIo;
                                    } else {
                                        refresh_open_inodes(ent);
                                    }
                                }
                                if (reply_status == abi::kErrOk) {
                                    const int32_t slot = g_fids.free_slot();
                                    if (slot < 0) {
                                        reply_status = abi::kErrNoMem;
                                    } else {
                                        g_fids[slot] = OpenFid{true, false, want_write, ent};
                                        reply_status = slot + 1;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            const uint32_t fid = msg.fid;
            if (fid == usr::kFsSpaceFid) {
                char* dst = msg.shm_id ? map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
                const uint64_t total_blks = fs.total_bytes / fs.sectorsize;
                const uint64_t used_blks = fs.bytes_used / fs.sectorsize;
                const uint64_t free_blks = (total_blks > used_blks) ? (total_blks - used_blks) : 0ULL;
                reply_status = usr::read_fs_space(
                    msg, dst,
                    {.blocks = total_blks, .free_blocks = free_blks,
                     .available_blocks = free_blks, .block_size = fs.sectorsize},
                    args.dev);
            } else if (!g_fids.open(fid)) {
                reply_status = abi::kErrBadFd;
            } else if (msg.shm_id == 0 || msg.len == 0) {
                reply_status = abi::kErrInval;
            } else {
                char* dst = map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len);
                if (!dst) {
                    reply_status = abi::kErrInval;
                } else if (g_fids[fid - 1u].is_ctl) {
                    char info[192];
                    const size_t p = usr::fmt_buf(
                        info, "btrfs rw=%u gen=%llu sectorsize=%u nodesize=%u chunks=%u total=%llu used=%llu\n",
                        fs.read_only ? 0u : 1u,
                        static_cast<unsigned long long>(fs.generation),
                        fs.sectorsize, fs.nodesize, static_cast<unsigned>(fs.chunks.size()),
                        static_cast<unsigned long long>(fs.total_bytes),
                        static_cast<unsigned long long>(fs.bytes_used));
                    const size_t n = usr::read_slice(info, p, msg.file_offset, dst + msg.shm_offset, msg.len);
                    reply_status = static_cast<int32_t>(n);
                } else if (g_fids[fid - 1u].inode.is_dir) {
                    if (!fs.list_dir(g_fids[fid - 1u].inode.ino, dir_buf)) {
                        reply_status = abi::kErrNoMem;
                    } else {
                        const size_t n = usr::read_slice(dir_buf.data(), dir_buf.size(),
                                                         msg.file_offset, dst + msg.shm_offset, msg.len);
                        reply_status = static_cast<int32_t>(n);
                    }
                } else {
                    size_t got = 0;
                    if (!fs.read_file(g_fids[fid - 1u].inode, msg.file_offset,
                                      reinterpret_cast<uint8_t*>(dst + msg.shm_offset),
                                      msg.len, &got)) {
                        reply_status = abi::kErrIo;
                    } else {
                        if (got < msg.len) dst[msg.shm_offset + got] = '\0';
                        reply_status = static_cast<int32_t>(got);
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kWrite)) {
            const uint32_t fid = msg.fid;
            if (!g_fids.open(fid)) {
                reply_status = abi::kErrBadFd;
            } else {
                const char* src = msg.data;
                size_t wlen = msg.len;
                bool bad_shm = false;
                if (msg.shm_id != 0) {
                    const char* cbuf = map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len);
                    if (!cbuf) bad_shm = true;
                    else src = cbuf + msg.shm_offset;
                } else if (wlen > sizeof(msg.data)) {
                    wlen = sizeof(msg.data);
                }
                if (bad_shm) {
                    reply_status = abi::kErrInval;
                } else if (g_fids[fid - 1u].is_ctl) {
                    if (usr::starts_with(src, wlen, "sync")) {
                        reply_status = fs.commit_transaction() ? static_cast<int32_t>(wlen) : abi::kErrIo;
                    } else if (usr::starts_with(src, wlen, "unmount")) {
                        bool in_use = false;
                        for (size_t i = 0; i < g_fids.size(); ++i) {
                            if (g_fids[i].used && (i + 1u) != fid) in_use = true;
                        }
                        if (msg.client_uid != 0) {
                            reply_status = abi::kErrPerm;
                        } else if (in_use) {
                            reply_status = abi::kErrBusy;
                        } else if (!fs.commit_transaction()) {
                            reply_status = abi::kErrIo;
                        } else {
                            ending = true;
                            reply_status = static_cast<int32_t>(wlen);
                        }
                    } else {
                        reply_status = abi::kErrInval;
                    }
                } else if (fs.read_only || !g_fids[fid - 1u].writable || g_fids[fid - 1u].inode.is_dir) {
                    reply_status = abi::kErrPerm;
                } else {
                    OpenFid& f = g_fids[fid - 1u];
                    const uint64_t foff = (msg.reserved & abi::kIpcFlagAppend) ? f.inode.size : msg.file_offset;
                    size_t written = 0;
                    if (!fs.write_file(f.inode, foff, reinterpret_cast<const uint8_t*>(src), wlen, &written)) {
                        reply_status = abi::kErrIo;
                    } else {
                        refresh_open_inodes(f.inode);
                        reply_status = static_cast<int32_t>(written);
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kFtruncate)) {
            if (fs.read_only) {
                reply_status = abi::kErrPerm;
            } else if (!g_fids.open(msg.fid) || !g_fids[msg.fid - 1u].writable) {
                reply_status = abi::kErrBadFd;
            } else if (g_fids[msg.fid - 1u].is_ctl || g_fids[msg.fid - 1u].inode.is_dir) {
                reply_status = abi::kErrInval;
            } else {
                OpenFid& f = g_fids[msg.fid - 1u];
                if (!fs.truncate_file(f.inode, msg.file_offset) || !fs.commit_transaction()) {
                    reply_status = abi::kErrIo;
                } else {
                    refresh_open_inodes(f.inode);
                    reply_status = abi::kErrOk;
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kMkdir)) {
            if (fs.read_only) {
                reply_status = abi::kErrPerm;
            } else {
                usr::IpcPathView pv(ring, msg);
                if (!pv.ok()) {
                    reply_status = abi::kErrInval;
                } else {
                    const char* sub = pv.data();
                    size_t slen = pv.len();
                    skip_mount(at, sub, slen);
                    btrfs::BtrfsInode parent{};
                    const char* leaf = nullptr;
                    size_t llen = 0;
                    uint64_t existing = 0;
                    if (!fs.resolve_parent(sub, slen, &parent, &leaf, &llen) || is_dot_or_dotdot(leaf, llen)) {
                        reply_status = abi::kErrInval;
                    } else if (fs.dir_lookup(parent.ino, leaf, llen, &existing)) {
                        reply_status = abi::kErrExists;
                    } else if (!fs.create_entry(parent.ino, leaf, llen, 0040755u, msg.client_uid, 0u, nullptr) ||
                               !fs.commit_transaction()) {
                        reply_status = abi::kErrIo;
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kUnlink)) {
            if (fs.read_only) {
                reply_status = abi::kErrPerm;
            } else {
                usr::IpcPathView pv(ring, msg);
                if (!pv.ok()) {
                    reply_status = abi::kErrInval;
                } else {
                    const char* sub = pv.data();
                    size_t slen = pv.len();
                    skip_mount(at, sub, slen);
                    btrfs::BtrfsInode ent{};
                    if (!fs.resolve_path(sub, slen, &ent) || ent.ino == fs.root_inode.ino) {
                        reply_status = abi::kErrNoEnt;
                    } else if (ent.is_dir && !fs.dir_is_empty(ent.ino)) {
                        reply_status = abi::kErrInval;
                    } else if (!fs.unlink_entry(sub, slen) || !fs.commit_transaction()) {
                        reply_status = abi::kErrIo;
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kRename)) {
            if (fs.read_only) {
                reply_status = abi::kErrPerm;
            } else {
                usr::IpcRenamePaths rp(ring, msg);
                if (!rp.ok()) {
                    reply_status = abi::kErrInval;
                } else {
                    const char* src = rp.src();
                    size_t slen = rp.slen();
                    const char* dst = rp.dst();
                    size_t dlen = rp.dlen();
                    skip_mount(at, src, slen);
                    skip_mount(at, dst, dlen);
                    btrfs::BtrfsInode sent{};
                    if (!fs.resolve_path(src, slen, &sent) || sent.ino == fs.root_inode.ino) {
                        reply_status = abi::kErrNoEnt;
                    } else if (!fs.rename_entry(src, slen, dst, dlen) || !fs.commit_transaction()) {
                        reply_status = abi::kErrIo;
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kFileControl)) {
            const auto fop = static_cast<abi::FileControl>(static_cast<uint32_t>(msg.file_offset));
            if (fop == abi::FileControl::kSync) {
                reply_status = fs.commit_transaction() ? abi::kErrOk : abi::kErrIo;
            } else {
                reply_status = abi::kErrNotImpl;
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kClose)) {
            const uint32_t fid = msg.fid;
            close_fid(fs, fid);
            if (use_last_fid && ch) ch->fid = 0;
        } else if (op == static_cast<uint32_t>(abi::OpCode::kStat)) {
            usr::IpcPathView pv(ring, msg);
            btrfs::BtrfsInode ent{};
            bool is_ctl = false;
            bool found = g_fids.open(msg.fid);
            if (found) {
                is_ctl = g_fids[msg.fid - 1u].is_ctl;
                ent = g_fids[msg.fid - 1u].inode;
                if (!is_ctl) (void)fs.read_inode(ent.ino, &ent);
            } else if (msg.fid == 0 && pv.ok()) {
                const char* sub = pv.data();
                size_t slen = pv.len();
                skip_mount(at, sub, slen);
                if (usr::str_eq(sub, slen, ".ctl")) {
                    is_ctl = true;
                    found = true;
                } else {
                    found = fs.resolve_path(sub, slen, &ent);
                }
            }
            if (!found) {
                reply_status = abi::kErrNoEnt;
            } else {
                const uint32_t kind = is_ctl ? 4u : (ent.is_dir ? 2u : (ent.is_symlink ? 3u : 1u));
                const uint64_t size64 = (is_ctl || ent.is_dir) ? 0ULL : ent.size;
                const uint32_t size32 = (size64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : static_cast<uint32_t>(size64);
                abi::StatInfo st{};
                st.inode = static_cast<uint32_t>(ent.ino);
                st.kind = kind;
                st.size = size32;
                st.blocks = static_cast<uint32_t>((size64 + 511ULL) / 512ULL);
                if (msg.shm_id != 0 && (msg.reserved & abi::kIpcFlagPathShm) == 0) {
                    char* dst = map_client_shm(ring, msg.shm_id, msg.shm_offset, sizeof(st));
                    if (dst) {
                        __builtin_memcpy(dst + msg.shm_offset, &st, sizeof(st));
                    }
                }
                reply_status = static_cast<int32_t>((kind << 28) | (size32 & 0x0FFFFFFFu));
                if (!is_ctl) {
                    reply_sq.aux[0] = abi::kReplyStat;
                    reply_sq.aux[1] = static_cast<uint64_t>(((size32 >> 28) & 0xFu) | abi::kReplyStatMtime);
                    reply_sq.aux[2] = abi::kStatModeValid | (ent.mode & 0xFFFu);
                    reply_sq.offset = ent.mtime_sec;
                    reply_sq.len = ent.mtime_nsec;
                }
            }
        } else {
            reply_status = abi::kErrNotImpl;
        }

        if (ch && ch->err == 0 && is_linked) {
            if (op == static_cast<uint32_t>(abi::OpCode::kOpen)) {
                if (reply_status >= 0) ch->fid = static_cast<uint32_t>(reply_status);
                else ch->err = reply_status;
            } else if (reply_status < 0) {
                ch->err = reply_status;
            }
        }
        if (ch && !is_linked) {
            ch->fid = 0;
            ch->err = 0;
        }

        reply_sq.op_flags = static_cast<uint32_t>(reply_status);
        usr::ring_call(ring, reply_sq);
        if (ending) usr::exit(ring, 0);
    }
}
