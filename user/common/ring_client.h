// Header-only IoRing client, Plan 9 VFS, SHM cache, and IPC helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "abi/syscall.h"

namespace usr {

inline void ring_init(abi::IoRing& ring) {
    ring.sq_head = 0;
    ring.sq_tail = 0;
    ring.cq_head = 0;
    ring.cq_tail = 0;
    ring.capacity = abi::kRingCapacity;
    ring.mask = abi::kRingMask;
}

inline void ring_push(abi::IoRing& ring, const abi::Sqe& sqe) {
    const uint32_t tail = ring.sq_tail;
    abi::Sqe& dst = ring.sq[tail & ring.mask];
    dst.opcode    = sqe.opcode;
    dst.flags     = sqe.flags;
    dst.reserved  = sqe.reserved;
    dst.handle    = sqe.handle;
    dst.offset    = sqe.offset;
    dst.addr      = sqe.addr;
    dst.len       = sqe.len;
    dst.op_flags  = sqe.op_flags;
    dst.user_data = sqe.user_data;
    dst.aux[0]    = sqe.aux[0];
    dst.aux[1]    = sqe.aux[1];
    dst.aux[2]    = sqe.aux[2];
    abi::atomic_store_rel(&ring.sq_tail, tail + 1);
}

inline bool ring_pop_cqe(abi::IoRing& ring, abi::Cqe& out) {
    const uint32_t head = ring.cq_head;
    const uint32_t tail = abi::atomic_load_acq(&ring.cq_tail);
    if (head == tail) {
        return false;
    }
    out = ring.cq[head & ring.mask];
    abi::atomic_store_rel(&ring.cq_head, head + 1);
    return true;
}

inline size_t cstr_len(const char* s) {
    size_t n = 0;
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

inline abi::Sqe make_sqe(abi::OpCode op,
                         uint32_t handle,
                         uint64_t addr,
                         uint32_t len,
                         uint32_t op_flags,
                         uint64_t user_data) {
    abi::Sqe sqe;
    sqe.opcode = static_cast<uint8_t>(op);
    sqe.flags = 0;
    sqe.reserved = 0;
    sqe.handle = handle;
    sqe.offset = 0;
    sqe.addr = addr;
    sqe.len = len;
    sqe.op_flags = op_flags;
    sqe.user_data = user_data;
    sqe.aux[0] = 0;
    sqe.aux[1] = 0;
    sqe.aux[2] = 0;
    return sqe;
}

inline int32_t ring_call(abi::IoRing& ring, const abi::Sqe& sqe) {
    ring_push(ring, sqe);
    // A synchronous service request stays at the SQ head while the server
    // runs. Re-enter to collect its reply without submitting a second request.
    do {
        abi::sys_ring_enter(&ring, 0);
        abi::Cqe cqe;
        if (ring_pop_cqe(ring, cqe)) return cqe.result;
    } while ((sqe.flags & abi::kSqeFlagWaitReply) && ring.sq_head != ring.sq_tail);
    return abi::kErrInval;
}

#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
inline constexpr uintptr_t kClientShmVa = 0x0000001000120000ULL;
#else
inline constexpr uintptr_t kClientShmVa = 0x10120000U;
#endif
inline constexpr uintptr_t kPathShmVa = kClientShmVa - 0x4000u;

// Scoped view over a single subpath carried by an IpcMsg (either inline in
// msg.data for short paths or via a kernel-owned SHM object when kIpcFlagPathShm
// is set). Unmaps any temporary path SHM on destruction so servers never leak slots.
class IpcPathView {
public:
    IpcPathView(abi::IoRing& ring, const abi::IpcMsg& msg) : ring_(ring) {
        if ((msg.reserved & abi::kIpcFlagPathShm) != 0) {
            if (msg.shm_id == 0 || msg.len >= abi::kPathMax) return;
            if (ring_call(ring_, make_sqe(abi::OpCode::kShmMap, msg.shm_id, kPathShmVa, 0, 0, 202)) != 0) {
                return;
            }
            mapped_id_ = msg.shm_id;
            ptr_ = reinterpret_cast<const char*>(kPathShmVa) + msg.shm_offset;
            len_ = msg.len;
            ok_ = true;
        } else {
            ptr_ = msg.data;
            len_ = (msg.len < sizeof(msg.data)) ? msg.len : (sizeof(msg.data) - 1u);
            ok_ = true;
        }
    }

    ~IpcPathView() {
        if (mapped_id_ != 0) {
            ring_call(ring_, make_sqe(abi::OpCode::kShmUnmap, mapped_id_, 0, 0, 0, 203));
        }
    }

    IpcPathView(const IpcPathView&) = delete;
    IpcPathView& operator=(const IpcPathView&) = delete;

    bool ok() const { return ok_; }
    const char* data() const { return ptr_; }
    size_t len() const { return len_; }

private:
    abi::IoRing& ring_;
    uint32_t mapped_id_ = 0;
    const char* ptr_ = "";
    size_t len_ = 0;
    bool ok_ = false;
};

// Scoped view over (src, dst) subpaths carried by a kRename IpcMsg.
class IpcRenamePaths {
public:
    IpcRenamePaths(abi::IoRing& ring, const abi::IpcMsg& msg) : ring_(ring) {
        const size_t sl = msg.len;
        const size_t dl = static_cast<size_t>(msg.file_offset);
        if (sl == 0 || sl >= abi::kPathMax || dl == 0 || dl >= abi::kPathMax) return;
        if ((msg.reserved & abi::kIpcFlagPathShm) != 0) {
            if (msg.shm_id == 0) return;
            if (ring_call(ring_, make_sqe(abi::OpCode::kShmMap, msg.shm_id, kPathShmVa, 0, 0, 202)) != 0) {
                return;
            }
            mapped_id_ = msg.shm_id;
            const char* base = reinterpret_cast<const char*>(kPathShmVa) + msg.shm_offset;
            src_ = base;
            slen_ = sl;
            dst_ = base + sl + 1u;
            dlen_ = dl;
            ok_ = true;
        } else {
            if (sl + 1u + dl >= sizeof(msg.data)) return;
            src_ = msg.data;
            slen_ = sl;
            dst_ = msg.data + sl + 1u;
            dlen_ = dl;
            ok_ = true;
        }
    }

    ~IpcRenamePaths() {
        if (mapped_id_ != 0) {
            ring_call(ring_, make_sqe(abi::OpCode::kShmUnmap, mapped_id_, 0, 0, 0, 203));
        }
    }

    IpcRenamePaths(const IpcRenamePaths&) = delete;
    IpcRenamePaths& operator=(const IpcRenamePaths&) = delete;

    bool ok() const { return ok_; }
    const char* src() const { return src_; }
    size_t slen() const { return slen_; }
    const char* dst() const { return dst_; }
    size_t dlen() const { return dlen_; }

private:
    abi::IoRing& ring_;
    uint32_t mapped_id_ = 0;
    const char* src_ = "";
    size_t slen_ = 0;
    const char* dst_ = "";
    size_t dlen_ = 0;
    bool ok_ = false;
};

// Single-request servers only need one client mapping at a time. Holding a
// mapping per client pins every short-lived command's SHM object indefinitely.
// window 0 maps the whole object; mapped_id tracks the id currently mapped at va.
inline char* map_client_shm_at(abi::IoRing& ring, uintptr_t va, uint32_t window, uint32_t& mapped_id,
                               uint32_t id, uint32_t offset = 0, uint32_t len = 0) {
    const uint32_t limit = window ? window : 65536u;
    if (!id || offset > limit || len > limit - offset) return nullptr;
    if (id != mapped_id) {
        if (mapped_id && ring_call(ring, make_sqe(abi::OpCode::kShmUnmap, mapped_id, 0, 0, 0, 201)) != 0)
            return nullptr;
        mapped_id = 0;
        if (ring_call(ring, make_sqe(abi::OpCode::kShmMap, id, va, window, 0, 200)) != 0)
            return nullptr;
        mapped_id = id;
    }
    return reinterpret_cast<char*>(va);
}

template<uintptr_t WindowVa = kClientShmVa, uint32_t WindowBytes = 4096>
inline char* map_client_shm(abi::IoRing& ring, uint32_t id, uint32_t offset = 0, uint32_t len = 0) {
    static uint32_t mapped_id = 0;
    return map_client_shm_at(ring, WindowVa, WindowBytes, mapped_id, id, offset, len);
}

// Batched server Reply+Recv in a single sys_ring_enter (L4 ReplyWait equivalent):
// submits optional kIpcReply + kIpcRecv together, cutting server traps per RPC in half
// and enabling immediate direct IPC handoff when the receive queue is empty.
inline int32_t ipc_reply_and_recv(abi::IoRing& ring, uint32_t recv_ep, abi::IpcMsg* msg_out,
                                  bool has_reply, uint32_t reply_req_id, uint32_t reply_status,
                                  uintptr_t reply_addr = 0, uint32_t reply_len = 0) {
    if (has_reply) {
        ring_push(ring, make_sqe(abi::OpCode::kIpcReply, reply_req_id, reply_addr, reply_len, reply_status, 240));
    }
    ring_push(ring, make_sqe(abi::OpCode::kIpcRecv, recv_ep,
                             reinterpret_cast<uintptr_t>(msg_out), sizeof(*msg_out), 0, 241));
    abi::sys_ring_enter(&ring, 0);
    int32_t recv_res = abi::kErrAgain;
    abi::Cqe cqe;
    while (ring_pop_cqe(ring, cqe)) {
        if (cqe.user_data == 241) {
            recv_res = cqe.result;
        }
    }
    return recv_res;
}

// Persistent per-server client SHM mapping cache (avoids per-RPC kShmMap/kShmUnmap + TLB flush).
#ifdef __sparc__
inline constexpr uintptr_t kShmStride = 8192u;
#else
inline constexpr uintptr_t kShmStride = 4096u;
#endif
struct ShmCache {
    static constexpr size_t kMaxIds = abi::kMaxShmObjects + 1u;
    uintptr_t base_va = 0;
    uintptr_t slots[kMaxIds]{};

    void init(uintptr_t base) {
        base_va = base;
        for (size_t i = 0; i < kMaxIds; ++i) slots[i] = 0;
    }

    char* map(abi::IoRing& ring, uint32_t shm_id) {
        if (shm_id == 0 || shm_id >= kMaxIds) return nullptr;
        if (slots[shm_id] == 0) {
            const uintptr_t va = base_va + static_cast<uintptr_t>(shm_id) * kShmStride;
            if (ring_call(ring, make_sqe(abi::OpCode::kShmMap, shm_id, va, 4096, 0, 200)) != 0) {
                return nullptr;
            }
            slots[shm_id] = va;
        }
        return reinterpret_cast<char*>(slots[shm_id]);
    }
};

// A server-answered open returns kErrAgain until reissued after the reply (or a full queue drains).
inline int32_t p9_open(abi::IoRing& ring, const char* path, uint32_t flags) {
    const abi::Sqe sqe = make_sqe(abi::OpCode::kOpen, 0, reinterpret_cast<uintptr_t>(path),
                                  static_cast<uint32_t>(cstr_len(path)), flags, 1);
    int32_t r = ring_call(ring, sqe);
    for (uint32_t i = 0; r == abi::kErrAgain; ++i) {
        if (i) (void)ring_call(ring, make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0)); // the reply is usually ready
        r = ring_call(ring, sqe);
    }
    return r;
}

// Swaps a probed device fd for an exclusive claim, as a mounted filesystem: blk-srv then refuses mkfs and other
// exclusive opens of overlapping disks and partitions. Returns the new fd, or an error with probe_fd still open.
inline int32_t claim_device(abi::IoRing& ring, const char* path, uint32_t flags, int32_t probe_fd) {
    const int32_t fd = p9_open(ring, path, flags | abi::kOpenExclusive);
    if (fd >= 0) ring_call(ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(probe_fd), 0, 0, 0, 1));
    return fd;
}

inline int32_t p9_read(abi::IoRing& ring, int32_t fd, void* buf, size_t len) {
    return ring_call(ring, make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd),
                                    reinterpret_cast<uintptr_t>(buf),
                                    static_cast<uint32_t>(len), 0, 2));
}

inline void queue_write(abi::IoRing& ring, int32_t fd, const char* msg, uint64_t tag) {
    ring_push(ring, make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                             reinterpret_cast<uintptr_t>(msg),
                             static_cast<uint32_t>(cstr_len(msg)), 0, tag));
}

inline void queue_close(abi::IoRing& ring, int32_t fd, uint64_t tag) {
    ring_push(ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd),
                             0, 0, 0, tag));
}

inline void queue_exit(abi::IoRing& ring, uint32_t code) {
    ring_push(ring, make_sqe(abi::OpCode::kExit, 0, 0, 0, code, 0));
}

// The part of a server-generated text at a read's file offset; NUL-terminated when it fits, so a
// reader that loops over the offset ends at the text's end.
inline size_t read_slice(const char* text, size_t len, uint64_t off, char* dst, size_t cap) {
    const size_t avail = off < len ? len - static_cast<size_t>(off) : 0;
    const size_t n = avail < cap ? avail : cap;
    for (size_t i = 0; i < n; ++i) dst[i] = text[off + i];
    if (n < cap) dst[n] = '\0';
    return n;
}

// Offset and length of that part, for replies that carry the bytes inline.
inline size_t read_window(size_t len, uint64_t off, size_t cap, size_t* start) {
    *start = off < len ? static_cast<size_t>(off) : len;
    return len - *start < cap ? len - *start : cap;
}

inline size_t append_str(char* out, size_t pos, const char* s) {
    while (*s != '\0') {
        out[pos++] = *s++;
    }
    return pos;
}

inline size_t append_uint(char* out, size_t pos, uint64_t value) {
    char tmp[21];
    size_t n = 0;
    // PIDs and most service counters fit in 32 bits. Only use software
    // division while the remaining digits actually need the wider type.
    while (value > UINT32_MAX) {
        uint32_t rem = 0;
        value = abi::divmod_u64_u32(value, 10, &rem);
        tmp[n++] = static_cast<char>('0' + rem);
    }
    uint32_t rest = static_cast<uint32_t>(value);
    do {
        tmp[n++] = static_cast<char>('0' + rest % 10u);
        rest /= 10u;
    } while (rest != 0);
    for (size_t i = 0; i < n; ++i) {
        out[pos++] = tmp[n - 1 - i];
    }
    return pos;
}

inline int32_t thread_spawn(abi::IoRing& ring, uintptr_t entry, uintptr_t stack_top, uintptr_t arg0) {
    abi::Sqe sqe = make_sqe(abi::OpCode::kThreadSpawn, 0, entry, 0, 0, 150);
    sqe.aux[0] = stack_top;
    sqe.aux[1] = arg0;
    return ring_call(ring, sqe);
}

inline int32_t futex_wait(abi::IoRing& ring, volatile uint32_t* addr, uint32_t expected) {
    return ring_call(ring, make_sqe(abi::OpCode::kFutexWait, 0,
                                    reinterpret_cast<uintptr_t>(addr), sizeof(uint32_t), expected, 151));
}

inline int32_t futex_wake(abi::IoRing& ring, volatile uint32_t* addr, uint32_t max_wake = 1) {
    return ring_call(ring, make_sqe(abi::OpCode::kFutexWake, 0,
                                    reinterpret_cast<uintptr_t>(addr), sizeof(uint32_t), max_wake, 152));
}

struct Mutex {
    volatile uint32_t state{0}; // 0 = unlocked, 1 = locked

    void lock(abi::IoRing& ring) {
        while (__atomic_exchange_n(&state, 1u, __ATOMIC_ACQUIRE) != 0u) {
            futex_wait(ring, &state, 1u);
        }
    }

    void unlock(abi::IoRing& ring) {
        __atomic_store_n(&state, 0u, __ATOMIC_RELEASE);
        futex_wake(ring, &state, 1u);
    }
};

} // namespace usr
