// Minimal freestanding POSIX libc implementation over IoRing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/unistd.h"
#include "libc/fcntl.h"
#include "libc/sys/wait.h"
#include "libc/sys/stat.h"
#include "libc/sys/socket.h"
#include "libc/dirent.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include "libc/stdio.h"
#include "libc/poll.h"
#include "libc/ctype.h"
#include "libc/errno.h"
#include "libc/math.h"
#include "libc/sys/mman.h"
#include "abi/endian.h"
#include "../common/memops.h"
#include "../common/ring_client.h"
#include "../common/tlsf.h"
#include "fltconv.h"
#include "internal.h"

extern "C" int main(int argc, char** argv);
extern "C" {
using InitFn = void (*)();
extern InitFn __init_array_start[] __attribute__((weak));
extern InitFn __init_array_end[] __attribute__((weak));
}

struct krnl_file {
    int      fd;
    bool     eof;
    bool     err;
    bool     is_std;
    int      unget_ch;
    uint32_t offset;
    krnl_libc::Thread* owner; // holds the lock `depth` times
    uint32_t depth;
    krnl_libc::Lock lock;
    krnl_file *next, *prev;   // open streams
    // Read buffer of file bytes [rbuf_off, rbuf_off + rbuf_len); grows on sequential refills.
    uint8_t* rbuf;
    uint32_t rbuf_cap, rbuf_len, rbuf_off;
};

namespace {

using krnl_libc::FileRef;
using krnl_libc::Guard;
using krnl_libc::Lock;
using krnl_libc::OpenFile;

pid_t g_pid = 0;
__thread uint32_t t_shm_id; // bounce buffer of one page
__thread char* t_shm_buf;

int g_cons_fd = -1;

// Locks in the order they nest; fork takes all of them.
Lock g_env_lock, g_streams_lock, g_files_lock, g_heap_lock;
Lock* const kForkLocks[] = {&krnl_libc::g_exit_list_lock, &krnl_libc::g_clock_lock, &g_env_lock, &g_streams_lock, &g_files_lock, &g_heap_lock};

OpenFile** g_files = nullptr; // by descriptor
int g_file_slots = 0;

void drop_file(OpenFile* f) {
    if (!f) return;
    {
        Guard g(g_files_lock);
        if (--f->refs) return;
    }
    free(f->sock);
    free(f);
}

void set_file(int fd, OpenFile* f) {
    if (fd < 0) return;
    OpenFile* old;
    {
        Guard g(g_files_lock);
        if (fd >= g_file_slots) {
            if (!f) return;
            const int n = fd + 1 > 2 * g_file_slots ? fd + 16 : 2 * g_file_slots;
            auto** bigger = static_cast<OpenFile**>(realloc(g_files, static_cast<size_t>(n) * sizeof(OpenFile*)));
            if (!bigger) return;
            memset(bigger + g_file_slots, 0, static_cast<size_t>(n - g_file_slots) * sizeof(OpenFile*));
            g_files = bigger;
            g_file_slots = n;
        }
        if (f) ++f->refs;
        old = g_files[fd];
        g_files[fd] = f;
    }
    drop_file(old);
}

void track_fd_path(int fd, const char* path) {
    const size_t len = strlen(path);
    auto* f = static_cast<OpenFile*>(calloc(1, sizeof(OpenFile) + len + 1));
    if (f) {
        f->refs = 1;
        memcpy(f->path, path, len + 1);
    }
    set_file(fd, f);
    drop_file(f);
}

bool tracked(const FileRef& f) { return f && f->path[0] != '\0'; }

bool is_regular(OpenFile& f) {
    if (f.kind == OpenFile::kUnknown) {
        abi::StatInfo info{};
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kStat, 0, reinterpret_cast<uintptr_t>(f.path), static_cast<uint32_t>(strlen(f.path)), 0, 11);
        sq.aux[0] = reinterpret_cast<uintptr_t>(&info);
        int32_t r;
        while ((r = usr::ring_call(krnl_libc::ring(), sq)) == abi::kErrAgain) usr::ring_call(krnl_libc::ring(), usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
        f.kind = r >= 0 && info.kind == 1 ? OpenFile::kRegular : OpenFile::kOther;
    }
    return f.kind == OpenFile::kRegular;
}

// Threads use the position of a regular file one after the other; other files may block.
class Position {
    Lock* held_;

public:
    explicit Position(const FileRef& f) : held_(krnl_libc::g_threaded && tracked(f) && is_regular(*f.get()) ? &f->position : nullptr) {
        if (held_) held_->lock();
    }
    ~Position() {
        if (held_) held_->unlock();
    }
    Position(const Position&) = delete;
    Position& operator=(const Position&) = delete;
};

struct JoinedPath {
    char inline_buf[256];
    char* heap_buf = nullptr;
    const char* ptr = nullptr;

    ~JoinedPath() {
        if (heap_buf) free(heap_buf);
    }

    const char* resolve(int dirfd, const char* pathname) {
        if (!pathname || pathname[0] == '\0') return nullptr;
        if (dirfd == AT_FDCWD || pathname[0] == '/') {
            ptr = pathname;
            return ptr;
        }
        const FileRef dir(dirfd);
        if (!tracked(dir)) return nullptr;
        const char* base = dir->path;
        const size_t blen = strlen(base);
        const size_t plen = strlen(pathname);
        const bool need_slash = (blen > 0 && base[blen - 1] != '/');
        const size_t total = blen + (need_slash ? 1u : 0u) + plen;
        if (total >= abi::kPathMax) return nullptr;
        char* out = inline_buf;
        if (total + 1u > sizeof(inline_buf)) {
            heap_buf = static_cast<char*>(malloc(total + 1u));
            if (!heap_buf) return nullptr;
            out = heap_buf;
        }
        size_t pos = 0;
        memcpy(out, base, blen);
        pos += blen;
        if (need_slash) out[pos++] = '/';
        memcpy(out + pos, pathname, plen);
        pos += plen;
        out[pos] = '\0';
        ptr = out;
        return ptr;
    }
};

uint32_t to_kern_open_flags(int flags) {
    uint32_t kf = 0;
    if (flags & O_RDONLY) kf |= abi::kOpenRead;
    if (flags & O_WRONLY) kf |= abi::kOpenWrite;
    if (flags & O_CREAT)  kf |= abi::kOpenCreate;
    if (flags & O_APPEND) kf |= abi::kOpenAppend;
    if (flags & O_TRUNC)  kf |= abi::kOpenTrunc;
    return kf;
}

bool ring_batch_3(abi::IoRing& ring, const abi::Sqe& s0, const abi::Sqe& s1, const abi::Sqe& s2,
                  int32_t out_res[3]) {
    usr::ring_push(ring, s0);
    usr::ring_push(ring, s1);
    usr::ring_push(ring, s2);
    uint32_t got = 0;
    for (int spins = 0; got < 3 && spins < 4096; ++spins) {
        abi::sys_ring_enter(&ring, 0);
        abi::Cqe cqe;
        while (got < 3 && usr::ring_pop_cqe(ring, cqe)) {
            out_res[got++] = cqe.result;
        }
    }
    return got == 3;
}

abi::IoRing& libc_ring() { return krnl_libc::ring(); }

int32_t sys_close(int fd) {
    return usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 3));
}

int32_t sys_dup(int oldfd, uint32_t newfd, uint32_t lowest = 0) {
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kDup2, static_cast<uint32_t>(oldfd), 0, 0, newfd, 2);
    sq.aux[0] = lowest;
    const int32_t r = usr::ring_call(libc_ring(), sq);
    if (r >= 0 && r != oldfd) set_file(r, FileRef(oldfd).get());
    return r;
}

// The record of an open descriptor, made now for an inherited one; empty if it is not open.
FileRef need_file(int fd) {
    if (FileRef f(fd); f) return f;
    const int32_t status = krnl_libc::file_status(fd, abi::kStatusGet);
    if (status < 0) return {};
    track_fd_path(fd, "");
    FileRef f(fd);
    if (f && (static_cast<uint32_t>(status) & abi::kStatusPipe)) f->kind = OpenFile::kPipe;
    return f;
}

bool ensure_libc_shm() {
    if (t_shm_buf != nullptr) return true;
    const int32_t sid = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 4096, 0, 9));
    if (sid <= 0) return false;
    const uintptr_t va = usr::shm_map(libc_ring(), static_cast<uint32_t>(sid), 4096);
    if (va == 0) {
        usr::shm_unmap(libc_ring(), static_cast<uint32_t>(sid));
        return false;
    }
    t_shm_id = static_cast<uint32_t>(sid);
    t_shm_buf = reinterpret_cast<char*>(va);
    return true;
}

constexpr int kMaxRingRetries = 2000;

int32_t ring_call_retry(abi::IoRing& ring, const abi::Sqe& sq, int max_tries = kMaxRingRetries) {
    int32_t r = abi::kErrAgain;
    for (int i = 0; i < max_tries; ++i) {
        r = usr::ring_call(ring, sq);
        if (r != abi::kErrAgain) return r;
        if (i >= 1) {
            (void)usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
        }
    }
    return abi::kErrAgain;
}

ssize_t io_result(int32_t r) {
    if (r >= 0) return r;
    switch (r) {
    case abi::kErrWouldBlock: errno = EAGAIN; break;
    case abi::kErrBadFd: errno = EBADF; break;
    case abi::kErrPerm: errno = EPERM; break;
    case abi::kErrNoMem: errno = ENOMEM; break;
    case abi::kErrReset: errno = EPIPE; break;
    case abi::kErrInval: errno = EINVAL; break;
    case abi::kErrNotImpl: errno = ENOSYS; break;
    case abi::kErrTimedOut: errno = ETIMEDOUT; break;
    default: errno = EIO;
    }
    return -1;
}

// The kernel copies between the buffer and the pipe itself; kErrAgain means that it has waited.
int32_t pipe_call(abi::OpCode op, int fd, const void* buf, size_t count) {
    constexpr size_t kMost = size_t{1} << 30;
    abi::Sqe sq = usr::make_sqe(op, static_cast<uint32_t>(fd), reinterpret_cast<uintptr_t>(buf), static_cast<uint32_t>(count < kMost ? count : kMost), 0, 2);
    sq.flags = abi::kSqeFlagWaitReply;
    int32_t r;
    while ((r = usr::ring_call(libc_ring(), sq)) == abi::kErrAgain) {}
    return r;
}

// A blocking write goes on until everything is written; up to PIPE_BUF bytes stay together.
ssize_t pipe_write(int fd, const void* buf, size_t count) {
    const auto* p = static_cast<const uint8_t*>(buf);
    size_t done = 0;
    while (done < count) {
        const int32_t r = pipe_call(abi::OpCode::kWrite, fd, p + done, count - done);
        if (r < 0) return done ? static_cast<ssize_t>(done) : io_result(r);
        done += static_cast<size_t>(r);
    }
    return static_cast<ssize_t>(done);
}

// `more`: only what is there already, after a part of the request was read.
ssize_t read_at(int fd, void* buf, size_t count, uint32_t offset, bool more = false) {
    if (count == 0) return 0;
    if (const FileRef f = need_file(fd); f && f->kind == OpenFile::kPipe) return io_result(pipe_call(abi::OpCode::kRead, fd, buf, count));
    const uint8_t nonblock = more ? abi::kSqeFlagNonBlock : 0;
    if (tracked(FileRef(fd)) && ensure_libc_shm()) {
        const size_t n = (count > 2048u) ? 2048u : count;
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(n), 0, 2);
        sq.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
        sq.aux[0] = t_shm_id;
        sq.offset = 0;
        sq.aux[1] = offset;
        sq.flags |= nonblock;
        const int32_t r = krnl_libc::file_call(sq);
        if (r > 0) {
            const size_t cp = (static_cast<size_t>(r) < n) ? static_cast<size_t>(r) : n;
            memcpy(buf, t_shm_buf, cp);
            return static_cast<ssize_t>(cp);
        }
        if (r == 0 || r == abi::kErrWouldBlock) return io_result(r);
    }
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), reinterpret_cast<uintptr_t>(buf),
                                static_cast<uint32_t>(count), 0, 2);
    sq.flags = nonblock;
    int32_t r = krnl_libc::file_call(sq);
    if (r == abi::kErrInval && ensure_libc_shm()) { // an inherited file of a server
        const size_t n = (count > 2048u) ? 2048u : count;
        sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(n), 0, 2);
        sq.flags = static_cast<uint8_t>(abi::kSqeFlagShm | abi::kSqeFlagWaitReply | nonblock);
        sq.aux[0] = t_shm_id;
        r = krnl_libc::file_call(sq);
        if (r > 0) memcpy(buf, t_shm_buf, static_cast<size_t>(r) < n ? static_cast<size_t>(r) : n);
    }
    return r == abi::kErrReset ? 0 : io_result(r); // the end of the stream after a hang-up
}

constexpr krnl_file std_stream(int fd) {
    krnl_file f{};
    f.fd = fd;
    f.is_std = true;
    f.unget_ch = -1;
    return f;
}
krnl_file g_stdin_obj = std_stream(0), g_stdout_obj = std_stream(1), g_stderr_obj = std_stream(2);
krnl_file* const kStdStreams[] = {&g_stdin_obj, &g_stdout_obj, &g_stderr_obj};
krnl_file* g_streams = nullptr; // the other open ones

// Holds a stream; a thread can do so more than once.
class StreamGuard {
    FILE* f_;

public:
    explicit StreamGuard(FILE* f) : f_(f) { if (f_) flockfile(f_); }
    ~StreamGuard() { if (f_) funlockfile(f_); }
    StreamGuard(const StreamGuard&) = delete;
    StreamGuard& operator=(const StreamGuard&) = delete;
};

char* g_env_buf = nullptr; // NAME=value strings
size_t g_env_len = 0;
bool g_env_cached = false;

// O(1) heap over kMap pools, growing by half the mapped size (at least 64 KiB) per pool.
heap::Tlsf g_heap;
size_t     g_heap_mapped = 0;

bool grow_heap(size_t n) {
    constexpr size_t kMaxHeapMap = 0x7FFFF000u;
    const size_t need = heap::Tlsf::pool_bytes_for(n);
    if (!need || need > kMaxHeapMap - 4095u) return false;
    const size_t exact = (need + 4095u) & ~static_cast<size_t>(4095u);
    size_t step = g_heap_mapped / 2u > 65536u ? g_heap_mapped / 2u : 65536u;
    if (step > kMaxHeapMap) step = kMaxHeapMap;
    size_t total = exact > step ? exact : (step + 4095u) & ~static_cast<size_t>(4095u);
    for (;;) {
        uint64_t va = 0;
        abi::Sqe mp = usr::make_sqe(abi::OpCode::kMap, 0, 0, static_cast<uint32_t>(total),
                                    abi::kProtRead | abi::kProtWrite, 1);
        mp.aux[0] = reinterpret_cast<uintptr_t>(&va);
        if (usr::ring_call(libc_ring(), mp) == 0 && va != 0) {
            if (!g_heap.add_pool(reinterpret_cast<void*>(static_cast<uintptr_t>(va)), total)) return false;
            g_heap_mapped += total;
            return true;
        }
        if (total == exact) return false;
        total = exact; // fall back to the exact size when memory is short
    }
}

char* read_proc_all(const char* path, size_t* out_len) {
    *out_len = 0;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return nullptr;
    size_t cap = 256;
    size_t len = 0;
    auto* buf = static_cast<char*>(malloc(cap));
    if (!buf) {
        close(fd);
        return nullptr;
    }
    for (;;) {
        if (cap - len < 256) {
            const size_t ncap = cap * 2;
            if (ncap < cap) {
                free(buf);
                close(fd);
                return nullptr;
            }
            auto* grown = static_cast<char*>(realloc(buf, ncap));
            if (!grown) {
                free(buf);
                close(fd);
                return nullptr;
            }
            buf = grown;
            cap = ncap;
        }
        const ssize_t r = pread(fd, buf + len, cap - len - 1, len);
        if (r <= 0) break;
        len += static_cast<size_t>(r);
    }
    close(fd);
    buf[len] = '\0';
    *out_len = len;
    return buf;
}

} // namespace

namespace krnl_libc {

__thread Thread* t_self;
bool g_threaded = false;
Thread* g_first = nullptr;
volatile uint32_t g_others = 0;
void (*g_thread_fork)(Fork phase) = nullptr;

void futex_wait(volatile uint32_t* at, uint32_t expected, uint32_t ms) { usr::futex_wait(ring(), at, expected, ms); }
void futex_wake(volatile uint32_t* at, uint32_t count) { usr::futex_wake(ring(), at, count); }

bool word_try_lock(volatile uint32_t* w) {
    uint32_t is = 0;
    return __atomic_compare_exchange_n(w, &is, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

void word_lock(volatile uint32_t* w) {
    if (word_try_lock(w)) return;
    while (__atomic_exchange_n(w, 2u, __ATOMIC_ACQUIRE) != 0) futex_wait(w, 2u);
}

void word_unlock(volatile uint32_t* w) {
    if (__atomic_exchange_n(w, 0u, __ATOMIC_RELEASE) == 2u) futex_wake(w, 1);
}

void release_buffers() {
    if (t_shm_buf) usr::shm_unmap(ring(), t_shm_id);
    t_shm_buf = nullptr;
    sock_release_buffer(true);
}

FileRef::FileRef(int fd) {
    Guard g(g_files_lock);
    if (fd < 0 || fd >= g_file_slots || !g_files[fd]) return;
    f_ = g_files[fd];
    ++f_->refs;
}

FileRef::~FileRef() { drop_file(f_); }

bool is_sock(int fd) {
    const FileRef f(fd);
    return f && f->sock;
}

bool set_sock(int fd, Sock* s) {
    track_fd_path(fd, "");
    const FileRef f(fd);
    if (f) f->sock = s;
    else free(s);
    return static_cast<bool>(f);
}

// The linker places thread-local data below the thread pointer (variant II) or above it (variant I).
extern "C" char __tdata_start[], __tdata_end[], __tbss_end[];
constexpr uintptr_t kTlsAlign = 64; // as in the linker scripts

size_t tls_room() { return ((static_cast<size_t>(__tbss_end - __tdata_start) + kTlsAlign - 1) & ~(kTlsAlign - 1)) + 3 * kTlsAlign; }

uintptr_t make_tls(uintptr_t at) {
    at = (at + kTlsAlign - 1) & ~(kTlsAlign - 1);
    const size_t image = static_cast<size_t>(__tdata_end - __tdata_start), all = static_cast<size_t>(__tbss_end - __tdata_start);
#if defined(__i386__) || defined(__x86_64__) || defined(__sparc__)
    const uintptr_t data = at, tp = at + ((all + kTlsAlign - 1) & ~(kTlsAlign - 1));
    *reinterpret_cast<uintptr_t*>(tp) = tp; // read through the segment on x86
#elif defined(__aarch64__)
    const uintptr_t data = at + kTlsAlign, tp = at; // after two words, aligned
#elif defined(__riscv)
    const uintptr_t data = at, tp = at;
#elif defined(__powerpc__) || defined(__mips__)
    const uintptr_t data = at, tp = at + 0x7000;
#else
#error "thread-local storage layout of this architecture"
#endif
    memcpy(reinterpret_cast<void*>(data), __tdata_start, image);
    memset(reinterpret_cast<void*>(data + image), 0, all - image);
    return tp;
}

} // namespace krnl_libc

bool krnl_libc::wait_ready(int fd, uint16_t events, uint16_t* now) {
    abi::PollFd p{fd, events, 0};
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kPoll, 0, reinterpret_cast<uintptr_t>(&p), 1, 0, 2);
    const bool waited = usr::ring_call(libc_ring(), sq) == 0;
    sq.op_flags = abi::kPollForever;
    while (waited && usr::ring_call(libc_ring(), sq) == abi::kErrIntr) {}
    if (now) *now = p.revents;
    return waited;
}

int32_t krnl_libc::file_status(int fd, uint32_t flags) {
    if (fd < 0) return abi::kErrBadFd;
    return usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kFileStatus, static_cast<uint32_t>(fd), 0, 0, flags, 2));
}

int32_t krnl_libc::file_call(const abi::Sqe& sq) {
    const uint16_t event = sq.opcode == static_cast<uint8_t>(abi::OpCode::kRead) ? abi::kPollIn : abi::kPollOut;
    for (uint32_t idle = 0;; ++idle) {
        const int32_t r = usr::ring_call(libc_ring(), sq);
        if (r != abi::kErrAgain) return r;
        if (sq.flags & abi::kSqeFlagNonBlock) return abi::kErrWouldBlock;
        if (wait_ready(static_cast<int>(sq.handle), event)) idle = 0;
        const bool sleep = idle >= 64; // only for servers without kServePoll
        if (idle) (void)usr::ring_call(libc_ring(), usr::make_sqe(sleep ? abi::OpCode::kSleep : abi::OpCode::kYield, 0, 0, 0, sleep ? 10 : 0, 2));
    }
}

int krnl_libc::dup_from(int fd, int lowest) {
    const int32_t r = lowest < 0 ? abi::kErrInval : sys_dup(fd, abi::kDupLowest, static_cast<uint32_t>(lowest));
    if (r >= 0) return r;
    errno = r == abi::kErrNoMem ? EMFILE : r == abi::kErrInval ? EINVAL : EBADF;
    return -1;
}

bool krnl_libc::replace_fd(int fd, int by) {
    const int32_t r = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kDup2, static_cast<uint32_t>(by), 0, 0, static_cast<uint32_t>(fd), 2));
    close(by);
    return r >= 0;
}

extern "C" {

FILE* stdin  = &g_stdin_obj;
FILE* stdout = &g_stdout_obj;
FILE* stderr = &g_stderr_obj;

[[noreturn]] static void start();

// Thread-local variables work in functions called from here, not in this one.
[[gnu::section(".text.user_entry")]] void _start(uintptr_t task_id) {
    static krnl_libc::Thread first;
    g_pid = static_cast<pid_t>(task_id & 0xFFFFFFu);
    first.tid = static_cast<uint32_t>(g_pid);
    usr::ring_init(first.ring);
    const uintptr_t tp = krnl_libc::make_tls(reinterpret_cast<uintptr_t>(__builtin_alloca(krnl_libc::tls_room())));
    usr::ring_call(first.ring, usr::make_sqe(abi::OpCode::kSetTls, 0, tp, 0, 0, 0));
    krnl_libc::g_first = &first;
    start();
}

[[noreturn, gnu::noinline]] static void start() {
    krnl_libc::t_self = krnl_libc::g_first;
    // Ensure POSIX stdin(0)/stdout(1)/stderr(2) are bound so user open() starts at fd >= 3.
    for (int sfd = 0; sfd < 3; ++sfd) {
        const int32_t probe = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kWrite,
                                                                   static_cast<uint32_t>(sfd), 0, 0, 0, 1));
        if (probe == abi::kErrBadFd) {
            const int32_t cfd = usr::p9_open(libc_ring(), "/dev/cons",
                                             sfd == 0 ? abi::kOpenRead : abi::kOpenWrite);
            if (cfd >= 0 && cfd != sfd) {
                (void)sys_dup(cfd, static_cast<uint32_t>(sfd));
                (void)sys_close(cfd);
            }
        }
    }
    int argc = 0;
    char* empty_argv[1] = {nullptr};
    char** argv = empty_argv;
    size_t raw_len = 0;
    char* raw = read_proc_all("/proc/argv", &raw_len);
    if (raw && raw_len > 0) {
        size_t count = 0;
        for (size_t i = 0; i < raw_len; ++i) {
            if (raw[i] == '\0') ++count;
        }
        if (raw[raw_len - 1] != '\0') ++count;
        auto** vec = static_cast<char**>(malloc((count + 1) * sizeof(char*)));
        if (vec) {
            size_t idx = 0;
            size_t pos = 0;
            while (pos < raw_len && idx < count) {
                vec[idx++] = raw + pos;
                while (pos < raw_len && raw[pos] != '\0') ++pos;
                if (pos < raw_len) ++pos;
            }
            vec[idx] = nullptr;
            argc = static_cast<int>(idx);
            argv = vec;
        }
    }
    using InitFn = void (*)();
    extern InitFn __init_array_start[] __attribute__((weak));
    extern InitFn __init_array_end[] __attribute__((weak));
    extern InitFn __fini_array_start[] __attribute__((weak));
    extern InitFn __fini_array_end[] __attribute__((weak));
    if (__init_array_start && __init_array_end) {
        for (InitFn* fn = __init_array_start; fn < __init_array_end; ++fn) {
            if (*fn) (*fn)();
        }
    }
    const int rc = main(argc, argv);
    exit(rc);
}

size_t strlen(const char* s) {
    size_t n = 0;
    while (s[n] != '\0') ++n;
    return n;
}

int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return static_cast<int>(static_cast<unsigned char>(*a)) -
           static_cast<int>(static_cast<unsigned char>(*b));
}

int strncmp(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i] || a[i] == '\0') {
            return static_cast<int>(static_cast<unsigned char>(a[i])) -
                   static_cast<int>(static_cast<unsigned char>(b[i]));
        }
    }
    return 0;
}

char* strcpy(char* dst, const char* src) {
    char* d = dst;
    while ((*d++ = *src++) != '\0') {}
    return dst;
}

void* memcpy(void* dst, const void* src, size_t n) {
    usr::memops::copy_up(dst, src, n);
    return dst;
}

void* memset(void* dst, int c, size_t n) {
    usr::memops::fill(dst, static_cast<uint8_t>(c), n);
    return dst;
}

void* memmove(void* dst, const void* src, size_t n) {
    if (dst < src) usr::memops::copy_up(dst, src, n);
    else if (dst > src) usr::memops::copy_down(dst, src, n);
    return dst;
}

int memcmp(const void* a, const void* b, size_t n) { return usr::memops::compare(a, b, n); }

int open(const char* path, int flags, ...) {
    if (!path) { errno = EINVAL; return -1; }
    const uint32_t kf = to_kern_open_flags(flags);
    const int32_t r = ring_call_retry(libc_ring(), usr::make_sqe(abi::OpCode::kOpen, 0,
                                                                 reinterpret_cast<uintptr_t>(path),
                                                                 static_cast<uint32_t>(strlen(path)),
                                                                 kf, 1));
    if (r >= 0) {
        track_fd_path(static_cast<int>(r), path);
        if (flags & O_NONBLOCK) (void)krnl_libc::file_status(r, abi::kStatusSet | abi::kStatusNonBlock);
        return static_cast<int>(r);
    }
    errno = r == abi::kErrAgain ? ETIMEDOUT : r == abi::kErrNoMem ? EMFILE : ENOENT;
    return -1;
}

int openat(int dirfd, const char* path, int flags, ...) {
    JoinedPath jp;
    const char* resolved = jp.resolve(dirfd, path);
    if (!resolved) { errno = ENOENT; return -1; }
    return open(resolved, flags);
}

ssize_t readfile(int dirfd, const char* pathname, void* buf, size_t count, int flags) {
    if (!buf && count > 0) return -1;
    JoinedPath jp;
    const char* path = jp.resolve(dirfd, pathname);
    if (!path) return -1;
    const uint32_t kf = to_kern_open_flags(flags) | abi::kOpenRead;
    const uint32_t plen = static_cast<uint32_t>(strlen(path));

    // Native 3-SQE linked batch: kOpen -> kRead(kSqeFlagLastFd) -> kClose(kSqeFlagLastFd).
    abi::Sqe s_open = usr::make_sqe(abi::OpCode::kOpen, 0, reinterpret_cast<uintptr_t>(path), plen, kf, 101);
    s_open.flags = abi::kSqeFlagLink;
    abi::Sqe s_read = usr::make_sqe(abi::OpCode::kRead, 0, reinterpret_cast<uintptr_t>(buf),
                                    static_cast<uint32_t>(count), 0, 102);
    s_read.flags = abi::kSqeFlagLink | abi::kSqeFlagLastFd;
    abi::Sqe s_close = usr::make_sqe(abi::OpCode::kClose, 0, 0, 0, 0, 103);
    s_close.flags = abi::kSqeFlagLastFd;

    int32_t res[3]{-1, -1, -1};
    if (!ring_batch_3(libc_ring(), s_open, s_read, s_close, res)) return -1;
    if (res[0] < 0) return -1;
    if (res[1] >= 0) return static_cast<ssize_t>(res[1]);

    // If inline IPC read returned kErrInval (e.g. count > 104 on an IPC-backed VFS file),
    // retry with a single 3-SQE zero-copy SHM batch for up to 2047 bytes.
    if (res[1] == abi::kErrInval && count > 0) {
        if (count <= 2047u && ensure_libc_shm()) {
            t_shm_buf[0] = '\0';
            abi::Sqe s_rshm = usr::make_sqe(abi::OpCode::kRead, 0, 0, static_cast<uint32_t>(count), 0, 104);
            s_rshm.flags = abi::kSqeFlagShm | abi::kSqeFlagLink | abi::kSqeFlagLastFd;
            s_rshm.aux[0] = t_shm_id;
            s_rshm.offset = 0;
            s_rshm.aux[1] = 0;
            int32_t sres[3]{-1, -1, -1};
            if (!ring_batch_3(libc_ring(), s_open, s_rshm, s_close, sres) || sres[0] < 0 || sres[1] < 0) {
                return -1;
            }
            const size_t cp = (static_cast<size_t>(sres[1]) < count) ? static_cast<size_t>(sres[1]) : count;
            if (cp > 0) memcpy(buf, t_shm_buf, cp);
            return static_cast<ssize_t>(cp);
        }
        // Fallback for large (> 2047B) IPC-backed files.
        const int fd = open(path, (flags & ~O_WRONLY) | O_RDONLY);
        if (fd < 0) return -1;
        size_t total = 0;
        auto* dst = static_cast<uint8_t*>(buf);
        while (total < count) {
            const ssize_t n = pread(fd, dst + total, count - total, total);
            if (n <= 0) break;
            total += static_cast<size_t>(n);
        }
        close(fd);
        return static_cast<ssize_t>(total);
    }
    return -1;
}

ssize_t writefile(int dirfd, const char* pathname, const void* buf, size_t count, int flags) {
    if (!buf && count > 0) return -1;
    JoinedPath jp;
    const char* path = jp.resolve(dirfd, pathname);
    if (!path) return -1;
    const uint32_t kf = (flags == 0)
        ? (abi::kOpenWrite | abi::kOpenCreate | abi::kOpenTrunc)
        : (to_kern_open_flags(flags) | abi::kOpenWrite);
    const uint32_t plen = static_cast<uint32_t>(strlen(path));

    abi::Sqe s_open = usr::make_sqe(abi::OpCode::kOpen, 0, reinterpret_cast<uintptr_t>(path), plen, kf, 111);
    s_open.flags = abi::kSqeFlagLink;
    abi::Sqe s_close = usr::make_sqe(abi::OpCode::kClose, 0, 0, 0, 0, 113);
    s_close.flags = abi::kSqeFlagLastFd;

    // Small attribute/file writes (<= 104B) fit inline in a single 3-SQE linked batch without SHM copy.
    if (count <= 104u) {
        abi::Sqe s_write = usr::make_sqe(abi::OpCode::kWrite, 0, reinterpret_cast<uintptr_t>(buf),
                                         static_cast<uint32_t>(count), 0, 112);
        s_write.flags = abi::kSqeFlagLink | abi::kSqeFlagLastFd;
        int32_t res[3]{-1, -1, -1};
        if (ring_batch_3(libc_ring(), s_open, s_write, s_close, res) && res[0] >= 0 && res[1] >= 0) {
            return static_cast<ssize_t>(res[1]);
        }
        if (res[0] < 0) return -1;
    }

    // Up to 2048B: single 3-SQE zero-copy SHM batch (kOpen -> kWrite(SHM) -> kClose).
    if (count > 0 && count <= 2048u && ensure_libc_shm()) {
        memcpy(t_shm_buf + 2048, buf, count);
        abi::Sqe s_wshm = usr::make_sqe(abi::OpCode::kWrite, 0, 0, static_cast<uint32_t>(count), 0, 114);
        s_wshm.flags = abi::kSqeFlagShm | abi::kSqeFlagLink | abi::kSqeFlagLastFd;
        s_wshm.aux[0] = t_shm_id;
        s_wshm.offset = 2048;
        int32_t sres[3]{-1, -1, -1};
        if (ring_batch_3(libc_ring(), s_open, s_wshm, s_close, sres) && sres[0] >= 0 && sres[1] >= 0) {
            return static_cast<ssize_t>(sres[1]);
        }
        if (sres[0] < 0) return -1;
    }

    // Fallback for > 2048B or kernel-only files that reject SHM writes.
    const int fd = open(path, (flags == 0) ? (O_WRONLY | O_CREAT | O_TRUNC) : (flags | O_WRONLY));
    if (fd < 0) return -1;
    size_t total = 0;
    const auto* src = static_cast<const uint8_t*>(buf);
    while (total < count) {
        const size_t chunk = ((count - total) > 2048u) ? 2048u : (count - total);
        const ssize_t n = pwrite(fd, src + total, chunk, total);
        if (n <= 0) break;
        total += static_cast<size_t>(n);
    }
    close(fd);
    return (total == count) ? static_cast<ssize_t>(total) : -1;
}

ssize_t read(int fd, void* buf, size_t count) {
    const FileRef f = need_file(fd);
    if (!f) { errno = EBADF; return -1; }
    if (f->sock) return recv(fd, buf, count, 0);
    if (tracked(f)) {
        const Position held(f);
        auto* dst = static_cast<uint8_t*>(buf);
        size_t total = 0;
        while (total < count) {
            const ssize_t r = read_at(fd, dst + total, count - total, f->offset, total != 0);
            if (r < 0 && total == 0) return -1;
            if (r <= 0) break;
            f->offset += static_cast<uint32_t>(r);
            total += static_cast<size_t>(r);
            if (static_cast<size_t>(r) < 2047u && total < count) {
                // Might be a short server chunk or EOF; loop once more only if needed for large reads.
                if (count <= 2047u) break;
            }
        }
        return static_cast<ssize_t>(total);
    }
    return read_at(fd, buf, count, 0);
}

off_t lseek(int fd, off_t offset, int whence) {
    const FileRef f = need_file(fd);
    if (!f) { errno = EBADF; return -1; }
    if (f->sock) { errno = ESPIPE; return -1; }
    const Position held(f);
    int64_t base = 0;
    if (whence == SEEK_SET) {
        base = 0;
    } else if (whence == SEEK_CUR) {
        base = static_cast<int64_t>(f->offset);
    } else if (whence == SEEK_END) {
        struct stat st{};
        if (tracked(f) && stat(f->path, &st) == 0) {
            base = static_cast<int64_t>(st.st_size);
        } else {
            base = static_cast<int64_t>(f->offset);
        }
    } else {
        errno = EINVAL;
        return -1;
    }
    const int64_t np = base + offset;
    if (np < 0) { errno = EINVAL; return -1; }
    f->offset = static_cast<uint32_t>(np);
    return static_cast<off_t>(np);
}

int fstat(int fd, struct stat* st) {
    const FileRef f(fd);
    if (!st || !tracked(f)) {
        errno = EBADF;
        return -1;
    }
    return stat(f->path, st);
}

int lstat(const char* path, struct stat* st) { return stat(path, st); }

ssize_t pread(int fd, void* buf, size_t count, size_t offset) {
    return read_at(fd, buf, count, static_cast<uint32_t>(offset));
}

ssize_t pwrite(int fd, const void* buf, size_t count, size_t offset) {
    if (count == 0) return 0;
    if (count <= 2048u && ensure_libc_shm()) {
        memcpy(t_shm_buf + 2048, buf, count);
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(count), 0, 2);
        sq.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
        sq.aux[0] = t_shm_id;
        sq.offset = 2048;
        sq.aux[1] = static_cast<uint32_t>(offset);
        return io_result(krnl_libc::file_call(sq));
    }
    return -1;
}

static ssize_t write_once(int fd, const void* buf, size_t count) {
    int target_fd = fd;
    const FileRef f = need_file(fd);
    if (!f && fd != 1 && fd != 2) { errno = EBADF; return -1; }
    if (count == 0) return 0;
    if (f && f->kind == OpenFile::kPipe) return pipe_write(fd, buf, count);
    const Position held(f);
    int32_t r = 0;
    if (count > sizeof(abi::IpcMsg::data) && ensure_libc_shm()) {
        const auto* p = static_cast<const uint8_t*>(buf);
        size_t done = 0;
        while (done < count) {
            const size_t ch = (count - done > 1024u) ? 1024u : (count - done);
            const size_t off = f ? f->offset : 0u;
            const ssize_t w = pwrite(target_fd, p + done, ch, off);
            if (w < 0 && f) return done ? static_cast<ssize_t>(done) : -1;
            if (w <= 0) {
                if (done > 0) return static_cast<ssize_t>(done);
                r = w < 0 ? static_cast<int32_t>(abi::kErrBadFd) : 0;
                break;
            }
            if (f) f->offset += static_cast<uint32_t>(w);
            done += static_cast<size_t>(w);
            if (static_cast<size_t>(w) < ch) return static_cast<ssize_t>(done);
        }
        if (done > 0) return static_cast<ssize_t>(done);
    } else {
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(target_fd),
                                    reinterpret_cast<uintptr_t>(buf),
                                    static_cast<uint32_t>(count), 0, 2);
        sq.flags = abi::kSqeFlagWaitReply;
        sq.aux[1] = f ? f->offset : 0u;
        r = krnl_libc::file_call(sq);
        if (r > 0 && f) f->offset += static_cast<uint32_t>(r);
    }
    if (r == abi::kErrBadFd && (fd == 1 || fd == 2)) {
        int cons = __atomic_load_n(&g_cons_fd, __ATOMIC_ACQUIRE);
        if (cons < 0) {
            const int mine = open("/dev/cons", O_WRONLY);
            if (__atomic_compare_exchange_n(&g_cons_fd, &cons, mine, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) cons = mine;
            else if (mine >= 0) close(mine);
        }
        if (cons >= 0 && count > 0) {
            if (count <= sizeof(abi::IpcMsg::data)) {
                r = ring_call_retry(libc_ring(), usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cons),
                                                               reinterpret_cast<uintptr_t>(buf),
                                                               static_cast<uint32_t>(count), 0, 2));
                if (r == abi::kErrAgain) { errno = EAGAIN; return -1; }
            } else if (count <= 4096u && ensure_libc_shm()) {
                memcpy(t_shm_buf, buf, count);
                abi::Sqe sq = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cons), 0, static_cast<uint32_t>(count), 0, 2);
                sq.flags = abi::kSqeFlagShm;
                sq.aux[0] = t_shm_id;
                sq.offset = 0;
                r = ring_call_retry(libc_ring(), sq);
                if (r == abi::kErrAgain) { errno = EAGAIN; return -1; }
            }
        }
    }
    return io_result(r);
}

ssize_t write(int fd, const void* buf, size_t count) {
    if (krnl_libc::is_sock(fd)) return send(fd, buf, count, 0);
    // Inherited stdout/stderr may be pipes, which accept less than asked once their buffer fills.
    if ((fd != 1 && fd != 2) || tracked(FileRef(fd)) || count == 0)
        return write_once(fd, buf, count);
    const auto* data = static_cast<const uint8_t*>(buf);
    size_t done = 0;
    while (done < count) {
        const ssize_t n = write_once(fd, data + done, count - done);
        if (n <= 0) return done ? static_cast<ssize_t>(done) : n;
        done += static_cast<size_t>(n);
    }
    return static_cast<ssize_t>(done);
}

int close(int fd) {
    set_file(fd, nullptr);
    if (sys_close(fd) >= 0) return 0;
    errno = EBADF;
    return -1;
}

int dup2(int oldfd, int newfd) {
    if (oldfd < 0 || newfd < 0) { errno = EBADF; return -1; }
    const int32_t r = sys_dup(oldfd, static_cast<uint32_t>(newfd));
    if (r >= 0) return static_cast<int>(r);
    errno = r == abi::kErrNoMem ? EMFILE : EBADF;
    return -1;
}

int dup(int oldfd) {
    const int32_t r = oldfd < 0 ? abi::kErrBadFd : sys_dup(oldfd, abi::kDupLowest);
    if (r >= 0) return static_cast<int>(r);
    errno = r == abi::kErrNoMem ? EMFILE : EBADF;
    return -1;
}

int chdir(const char* path) {
    if (!path || path[0] == '\0') { errno = EINVAL; return -1; }
    const int32_t r = ring_call_retry(libc_ring(), usr::make_sqe(abi::OpCode::kChdir, 0,
                                                                 reinterpret_cast<uintptr_t>(path),
                                                                 static_cast<uint32_t>(strlen(path)), 0, 2));
    if (r == 0) return 0;
    errno = (r == abi::kErrAgain) ? EAGAIN : ENOENT;
    return -1;
}

char* getcwd(char* buf, size_t size) {
    if (!buf || size < 2) return nullptr;
    const ssize_t n = readfile(AT_FDCWD, "/proc/cwd", buf, size - 1, 0);
    if (n <= 0) return nullptr;
    buf[n] = '\0';
    return buf;
}

int execve(const char* path, char* const argv[], char* const envp[]) {
    if (!path || path[0] == '\0') return -1;
    struct stat st{};
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 52 ||
        static_cast<uint64_t>(st.st_size) > 0xFFFFF000ULL) {
        return -1;
    }
    const size_t total = static_cast<size_t>(st.st_size);
    uint8_t* elf = static_cast<uint8_t*>(malloc(total));
    if (!elf) return -1;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) {
        free(elf);
        return -1;
    }
    size_t rtot = 0;
    while (rtot < total) {
        const size_t chunk = (total - rtot > 1536u) ? 1536u : (total - rtot);
        const ssize_t n = read_at(fd, elf + rtot, chunk, static_cast<uint32_t>(rtot));
        if (n <= 0) break;
        rtot += static_cast<size_t>(n);
    }
    close(fd);
    if (rtot != total) {
        free(elf);
        return -1;
    }
    if (envp != nullptr) {
        char ebuf[256]{};
        size_t ep = 0;
        for (size_t i = 0; envp[i] != nullptr; ++i) {
            if (ep > 0 && ep + 1 < sizeof(ebuf)) ebuf[ep++] = ' ';
            const size_t l = strlen(envp[i]);
            for (size_t j = 0; j < l && ep + 1 < sizeof(ebuf); ++j) ebuf[ep++] = envp[i][j];
        }
        ebuf[ep] = '\0';
        const int efd = open("/proc/env", O_WRONLY);
        if (efd >= 0) {
            write(efd, ebuf, ep);
            close(efd);
        }
    }
    char abuf[128]{};
    size_t ap = 0;
    if (argv != nullptr) {
        for (size_t i = 0; argv[i] != nullptr; ++i) {
            if (ap > 0 && ap + 1 < sizeof(abuf)) abuf[ap++] = ' ';
            const size_t l = strlen(argv[i]);
            for (size_t j = 0; j < l && ap + 1 < sizeof(abuf); ++j) abuf[ap++] = argv[i][j];
        }
    }
    abuf[ap] = '\0';

    abi::Sqe sq = usr::make_sqe(abi::OpCode::kExec, 0,
                                reinterpret_cast<uintptr_t>(elf),
                                static_cast<uint32_t>(rtot),
                                abi::kSpawnElfBuf, 2);
    if (ap > 0) {
        sq.aux[0] = reinterpret_cast<uintptr_t>(abuf);
        sq.aux[1] = static_cast<uint64_t>(ap);
    }
    usr::ring_call(libc_ring(), sq);
    free(elf);
    return -1;
}

int execv(const char* path, char* const argv[]) {
    return execve(path, argv, nullptr);
}

int poll(struct pollfd* fds, nfds_t nfds, int timeout_ms) {
    static_assert(sizeof(struct pollfd) == sizeof(abi::PollFd));
    if (!fds && nfds) { errno = EFAULT; return -1; }
    const uint32_t ms = timeout_ms < 0 ? abi::kPollForever : static_cast<uint32_t>(timeout_ms);
    const abi::Sqe sq = usr::make_sqe(abi::OpCode::kPoll, 0, reinterpret_cast<uintptr_t>(fds), nfds, ms, 2);
    const int32_t r = usr::ring_call(libc_ring(), sq);
    if (r >= 0) return r;
    errno = r == abi::kErrIntr ? EINTR : r == abi::kErrNoMem ? ENOMEM : r == abi::kErrPerm ? EFAULT : EINVAL;
    return -1;
}

int stat(const char* path, struct stat* st) {
    if (!path || !st) { errno = EINVAL; return -1; }
    abi::StatInfo ki{};
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kStat, 0, reinterpret_cast<uintptr_t>(path),
                                static_cast<uint32_t>(strlen(path)), 0, 11);
    sq.aux[0] = reinterpret_cast<uintptr_t>(&ki);
    const int32_t r = ring_call_retry(libc_ring(), sq);
    if (r < 0) {
        errno = (r == abi::kErrAgain) ? ETIMEDOUT : ENOENT;
        return -1;
    }
    st->st_ino = ki.inode;
    st->st_mode = (ki.kind == 2u) ? (S_IFDIR | 0755u) : (S_IFREG | 0644u);
    st->st_size = ki.size;
    st->st_blocks = ki.blocks;
    return 0;
}

int mkdir(const char* path, uint32_t /*mode*/) {
    if (!path) { errno = EINVAL; return -1; }
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kMkdir, 0, reinterpret_cast<uintptr_t>(path),
                                static_cast<uint32_t>(strlen(path)), 0, 12);
    const int32_t r = ring_call_retry(libc_ring(), sq);
    if (r == 0) return 0;
    errno = (r == abi::kErrAgain) ? EAGAIN : EIO;
    return -1;
}

int unlink(const char* path) {
    if (!path) { errno = EINVAL; return -1; }
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kUnlink, 0, reinterpret_cast<uintptr_t>(path),
                                static_cast<uint32_t>(strlen(path)), 0, 13);
    const int32_t r = ring_call_retry(libc_ring(), sq);
    if (r == 0) return 0;
    errno = (r == abi::kErrAgain) ? EAGAIN : ENOENT;
    return -1;
}

int rename(const char* oldpath, const char* newpath) {
    if (!oldpath || !newpath) { errno = EINVAL; return -1; }
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kRename, 0, reinterpret_cast<uintptr_t>(oldpath),
                                static_cast<uint32_t>(strlen(oldpath)), 0, 14);
    sq.aux[0] = reinterpret_cast<uintptr_t>(newpath);
    sq.aux[1] = strlen(newpath);
    const int32_t r = ring_call_retry(libc_ring(), sq);
    if (r == 0) return 0;
    errno = (r == abi::kErrAgain) ? EAGAIN : EIO;
    return -1;
}

struct krnl_dir {
    char buf[4096];
    size_t len;
    size_t pos;
    struct dirent ent;
};

DIR* opendir(const char* path) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return nullptr;
    auto* d = static_cast<krnl_dir*>(calloc(1, sizeof(krnl_dir)));
    if (!d) { close(fd); return nullptr; }
    const ssize_t n = read(fd, d->buf, sizeof(d->buf) - 1);
    close(fd);
    if (n > 0) {
        d->len = static_cast<size_t>(n);
        d->buf[d->len] = '\0';
    }
    return d;
}

struct dirent* readdir(DIR* d) {
    if (!d) return nullptr;
    while (d->pos < d->len && (d->buf[d->pos] == ' ' || d->buf[d->pos] == '\n' || d->buf[d->pos] == '\r')) {
        ++d->pos;
    }
    if (d->pos >= d->len || d->buf[d->pos] == '\0') return nullptr;
    size_t k = 0;
    while (d->pos < d->len && d->buf[d->pos] != ' ' && d->buf[d->pos] != '\n' &&
           d->buf[d->pos] != '\r' && d->buf[d->pos] != '\0') {
        if (k + 1 < sizeof(d->ent.d_name)) d->ent.d_name[k++] = d->buf[d->pos];
        ++d->pos;
    }
    d->ent.d_name[k] = '\0';
    d->ent.d_type = (k > 0 && d->ent.d_name[k - 1] == '/') ? DT_DIR : DT_REG;
    return &d->ent;
}

void rewinddir(DIR* d) {
    if (d) d->pos = 0;
}

int closedir(DIR* d) {
    if (!d) return -1;
    free(d);
    return 0;
}

int pipe(int fds[2]) {
    int32_t p[2] = {-1, -1};
    const int32_t r = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kPipe, 0,
                                                                reinterpret_cast<uintptr_t>(p),
                                                                sizeof(p), 0, 4));
    if (r != 0) {
        errno = r == abi::kErrNoMem ? EMFILE : EFAULT;
        return -1;
    }
    fds[0] = p[0];
    fds[1] = p[1];
    return 0;
}

// The child has the calling thread alone; locks the others held are free in it.
pid_t fork(void) {
    using krnl_libc::Fork;
    if (krnl_libc::g_thread_fork) krnl_libc::g_thread_fork(Fork::kPrepare);
    for (Lock* l : kForkLocks) l->lock();
    const pid_t r = static_cast<pid_t>(usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kFork, 0, 0, 0, 0, 5)));
    if (r == 0) {
        g_pid = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kGetId, 0, 0, 0, 0, 5));
        krnl_libc::t_self->tid = static_cast<uint32_t>(g_pid);
        krnl_libc::g_first = krnl_libc::t_self;
        krnl_libc::g_others = 0;
        t_shm_buf = nullptr; // the mappings stayed with the parent
        krnl_libc::sock_release_buffer(false);
        const auto free_stream = [](krnl_file& f) {
            if (f.owner == krnl_libc::t_self) return;
            f.owner = nullptr;
            f.lock.reset();
        };
        for (krnl_file* f : kStdStreams) free_stream(*f);
        for (krnl_file* f = g_streams; f; f = f->next) free_stream(*f);
        for (int i = 0; i < g_file_slots; ++i) if (g_files[i]) g_files[i]->position.reset();
        for (Lock* l : kForkLocks) l->reset();
        if (krnl_libc::g_exiting_thread != krnl_libc::t_self) krnl_libc::g_exiting.reset();
    } else {
        for (size_t i = sizeof(kForkLocks) / sizeof(kForkLocks[0]); i > 0; --i) kForkLocks[i - 1]->unlock();
    }
    if (krnl_libc::g_thread_fork) krnl_libc::g_thread_fork(r == 0 ? Fork::kChild : Fork::kParent);
    if (r < 0) {
        errno = r == abi::kErrNoMem ? EAGAIN : ENOSYS;
        return -1;
    }
    return r;
}

pid_t getpid(void) {
    return g_pid;
}

pid_t waitpid(pid_t pid, int* status, int options) {
    if (pid < -1) { errno = ECHILD; return -1; }
    const bool nohang = (options & WNOHANG) != 0, any = pid <= 0; // all processes are in one group
    uint32_t code = 0, sig = 0;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kWait, any ? 0u : static_cast<uint32_t>(pid), 0, 0,
                                 (any ? abi::kWaitChildren : 0u) | (nohang ? abi::kWaitNoHang : 0u), 6);
    if (any) sqe.aux[0] = reinterpret_cast<uintptr_t>(&code);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&sig);
    const int32_t rc = nohang ? usr::ring_call(libc_ring(), sqe) : ring_call_retry(libc_ring(), sqe);
    if (rc == abi::kErrAgain && nohang) return 0;
    if (rc < 0) {
        errno = rc == abi::kErrAgain ? EAGAIN : ECHILD;
        return -1;
    }
    if (!any) code = static_cast<uint32_t>(rc);
    if (status) *status = static_cast<int>(sig ? sig : (code & 0xFFu) << 8);
    return any ? rc : pid;
}

// For functions that a signal handler may call: the ring of the thread can have a request in progress then.
static int32_t call_in_handler(const abi::Sqe& sqe) {
    abi::IoRing ring;
    usr::ring_init(ring);
    return usr::ring_call(ring, sqe);
}

void _exit(int status) {
    (void)call_in_handler(usr::make_sqe(abi::OpCode::kExit, 0, 0, 0, static_cast<uint32_t>(status) & 0xFFu, 7));
    for (;;) {}
}

static void* heap_alloc(size_t size) {
    if (void* p = g_heap.alloc(size)) return p;
    return grow_heap(size) ? g_heap.alloc(size) : nullptr;
}

void* malloc(size_t size) {
    if (size == 0) return nullptr;
    void* p;
    {
        Guard g(g_heap_lock);
        p = heap_alloc(size);
    }
    if (!p) errno = ENOMEM;
    return p;
}

void* calloc(size_t nmemb, size_t size) {
    if (nmemb == 0u || size == 0u) return malloc(0u);
    if (nmemb > 0x7FFF0000u || size > 0x7FFF0000u) return nullptr;
    if (nmemb > 0x7FFF0000u / size) return nullptr;
    const size_t total = nmemb * size;
    void* p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void* realloc(void* ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return nullptr; }
    size_t old;
    {
        Guard g(g_heap_lock);
        if (void* p = g_heap.resize(ptr, size)) return p;
        old = g_heap.usable(ptr);
    }
    if (!old) return nullptr;
    void* np = malloc(size);
    if (!np) return nullptr;
    memcpy(np, ptr, old < size ? old : size);
    free(ptr);
    return np;
}

void free(void* ptr) {
    if (!ptr) return;
    Guard g(g_heap_lock);
    g_heap.release(ptr);
}

static uint64_t u64_divmod(uint64_t n, uint32_t d, uint32_t* rem_out) {
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; --i) {
        r = (r << 1) | ((n >> i) & 1ULL);
        if (r >= d) { r -= d; q |= (1ULL << i); }
    }
    if (rem_out) *rem_out = static_cast<uint32_t>(r);
    return q;
}

int vsnprintf(char* buf, size_t cap, const char* fmt, va_list ap) {
    size_t pos = 0;
    auto emit = [&](char c) {
        if (cap > 0 && pos + 1 < cap) buf[pos] = c;
        ++pos;
    };
    auto emit_pad = [&](int count, char ch) {
        for (int k = 0; k < count; ++k) emit(ch);
    };
    for (size_t i = 0; fmt[i] != '\0'; ++i) {
        if (fmt[i] != '%') {
            emit(fmt[i]);
            continue;
        }
        ++i;
        if (fmt[i] == '\0') break;
        bool left = false, plus = false, space = false, zero = false, alt = false;
        while (true) {
            if (fmt[i] == '-') { left = true; ++i; }
            else if (fmt[i] == '+') { plus = true; ++i; }
            else if (fmt[i] == ' ') { space = true; ++i; }
            else if (fmt[i] == '0') { zero = true; ++i; }
            else if (fmt[i] == '#') { alt = true; ++i; }
            else break;
        }
        (void)alt;
        int width = 0;
        if (fmt[i] == '*') { width = va_arg(ap, int); if (width < 0) { left = true; width = -width; } ++i; }
        else while (fmt[i] >= '0' && fmt[i] <= '9') { width = width * 10 + (fmt[i++] - '0'); }
        int prec = -1;
        if (fmt[i] == '.') {
            ++i;
            prec = 0;
            if (fmt[i] == '*') { prec = va_arg(ap, int); if (prec < 0) prec = -1; ++i; }
            else while (fmt[i] >= '0' && fmt[i] <= '9') { prec = prec * 10 + (fmt[i++] - '0'); }
        }
        int lmod = 0;
        bool long_double = false;
        if (fmt[i] == 'l') { lmod = 1; ++i; if (fmt[i] == 'l') { lmod = 2; ++i; } }
        else if (fmt[i] == 'h') { ++i; if (fmt[i] == 'h') ++i; }
        else if (fmt[i] == 'z' || fmt[i] == 't') { lmod = (sizeof(size_t) == 8) ? 2 : 0; ++i; }
        else if (fmt[i] == 'j') { lmod = 2; ++i; }
        else if (fmt[i] == 'L') { long_double = true; ++i; }

        const char spec = fmt[i];
        if (spec == '\0') break;
        if (spec == '%') {
            emit('%');
        } else if (spec == 'n') {
            if (lmod == 2) *va_arg(ap, long long*) = static_cast<long long>(pos);
            else if (lmod == 1) *va_arg(ap, long*) = static_cast<long>(pos);
            else *va_arg(ap, int*) = static_cast<int>(pos);
        } else if (spec == 'c') {
            const char ch = static_cast<char>(va_arg(ap, int));
            if (!left && width > 1) emit_pad(width - 1, ' ');
            emit(ch);
            if (left && width > 1) emit_pad(width - 1, ' ');
        } else if (spec == 's') {
            const char* s = va_arg(ap, const char*);
            if (!s) s = "(null)";
            size_t len = strlen(s);
            if (prec >= 0 && static_cast<size_t>(prec) < len) len = static_cast<size_t>(prec);
            const int pad = (width > static_cast<int>(len)) ? (width - static_cast<int>(len)) : 0;
            if (!left) emit_pad(pad, ' ');
            for (size_t k = 0; k < len; ++k) emit(s[k]);
            if (left) emit_pad(pad, ' ');
        } else if (spec == 'd' || spec == 'i' || spec == 'u' || spec == 'x' || spec == 'X' || spec == 'o' || spec == 'p') {
            bool is_signed = (spec == 'd' || spec == 'i');
            uint64_t uv = 0;
            bool neg = false;
            const uint64_t orig_uv = [&]() -> uint64_t {
                if (spec == 'p') {
                    return reinterpret_cast<uintptr_t>(va_arg(ap, void*));
                } else if (is_signed) {
                    int64_t sv = (lmod == 2) ? va_arg(ap, long long) : (lmod == 1) ? va_arg(ap, long) : va_arg(ap, int);
                    if (sv < 0) { neg = true; return static_cast<uint64_t>(-sv); }
                    return static_cast<uint64_t>(sv);
                } else {
                    return (lmod == 2) ? va_arg(ap, unsigned long long) : (lmod == 1) ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
                }
            }();
            uv = orig_uv;
            const uint32_t base = (spec == 'x' || spec == 'X' || spec == 'p') ? 16u : (spec == 'o' ? 8u : 10u);
            const char* digs = (spec == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            char tmp[32];
            int n = 0;
            if (uv == 0) {
                if (prec != 0 || (alt && spec == 'o')) tmp[n++] = '0';
            } else {
                while (uv > 0) { uint32_t rem = 0; uv = u64_divmod(uv, base, &rem); tmp[n++] = digs[rem]; }
            }
            const char* pfx = "";
            if (spec == 'p') pfx = "0x";
            else if (alt && orig_uv != 0 && spec == 'x') pfx = "0x";
            else if (alt && orig_uv != 0 && spec == 'X') pfx = "0X";
            else if (alt && orig_uv != 0 && spec == 'o') pfx = "0";
            else if (neg) pfx = "-";
            else if (plus && is_signed) pfx = "+";
            else if (space && is_signed) pfx = " ";
            const int plen = static_cast<int>(strlen(pfx));
            const int zpad = (prec > n) ? (prec - n) : 0;
            const int total = plen + zpad + n;
            const int pad = (width > total) ? (width - total) : 0;
            if (!left && (!zero || prec >= 0)) emit_pad(pad, ' ');
            for (int k = 0; k < plen; ++k) emit(pfx[k]);
            if (!left && zero && prec < 0) emit_pad(pad, '0');
            emit_pad(zpad, '0');
            while (n > 0) emit(tmp[--n]);
            if (left) emit_pad(pad, ' ');
        } else if (spec == 'f' || spec == 'F' || spec == 'e' || spec == 'E' || spec == 'g' || spec == 'G' || spec == 'a' || spec == 'A') {
            const double v = long_double ? static_cast<double>(va_arg(ap, long double)) : va_arg(ap, double);
            libc_flt::FmtBuf fb;
            size_t pfx_len = 0;
            libc_flt::format_double(fb, v, spec, prec, alt, plus, space, &pfx_len);
            const bool is_special = isnan(v) || isinf(v);
            const int flen = static_cast<int>(fb.len);
            const int pad = (width > flen) ? (width - flen) : 0;
            if (!left && (!zero || is_special)) emit_pad(pad, ' ');
            for (size_t k = 0; k < pfx_len && k < fb.len; ++k) emit(fb.p[k]);
            if (!left && zero && !is_special) emit_pad(pad, '0');
            for (size_t k = pfx_len; k < fb.len; ++k) emit(fb.p[k]);
            if (left) emit_pad(pad, ' ');
        }
    }
    if (cap > 0) buf[(pos < cap) ? pos : (cap - 1)] = '\0';
    return static_cast<int>(pos);
}

int vsprintf(char* buf, const char* fmt, va_list ap) {
    return vsnprintf(buf, 65536u, fmt, ap);
}

int sprintf(char* buf, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, 65536u, fmt, ap);
    va_end(ap);
    return n;
}

int snprintf(char* buf, size_t cap, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

char* getenv(const char* name) {
    if (!name || name[0] == '\0') return nullptr;
    Guard g(g_env_lock);
    if (!g_env_cached) {
        free(g_env_buf);
        g_env_buf = read_proc_all("/proc/env", &g_env_len);
        for (size_t i = 0; g_env_buf && i < g_env_len; ++i) if (g_env_buf[i] == ' ' || g_env_buf[i] == '\n') g_env_buf[i] = '\0';
        g_env_cached = true;
    }
    const size_t nlen = strlen(name);
    for (size_t at = 0; g_env_buf && at < g_env_len; at += strlen(g_env_buf + at) + 1)
        if (strncmp(g_env_buf + at, name, nlen) == 0 && g_env_buf[at + nlen] == '=') return g_env_buf + at + nlen + 1;
    return nullptr;
}

int setenv(const char* name, const char* value, int /*overwrite*/) {
    if (!name || !value) return -1;
    Guard g(g_env_lock);
    size_t cur_len = 0;
    char* cur = read_proc_all("/proc/env", &cur_len);
    const size_t nlen = strlen(name);
    const size_t vlen = strlen(value);
    const size_t need = cur_len + 1 + nlen + 1 + vlen + 1;
    auto* next = static_cast<char*>(realloc(cur, need));
    if (!next) {
        free(cur);
        return -1;
    }
    size_t pos = cur_len;
    if (pos > 0 && next[pos - 1] != ' ') next[pos++] = ' ';
    memcpy(next + pos, name, nlen);
    pos += nlen;
    next[pos++] = '=';
    memcpy(next + pos, value, vlen);
    pos += vlen;
    next[pos] = '\0';
    const int wfd = open("/proc/env", O_WRONLY);
    if (wfd < 0) {
        free(next);
        return -1;
    }
    const ssize_t wr = write(wfd, next, pos);
    close(wfd);
    free(next);
    g_env_cached = false;
    return (wr >= 0) ? 0 : -1;
}

void flockfile(FILE* f) {
    if (__atomic_load_n(&f->owner, __ATOMIC_RELAXED) != krnl_libc::t_self) {
        f->lock.lock();
        __atomic_store_n(&f->owner, krnl_libc::t_self, __ATOMIC_RELAXED);
    }
    ++f->depth;
}

int ftrylockfile(FILE* f) {
    if (__atomic_load_n(&f->owner, __ATOMIC_RELAXED) != krnl_libc::t_self) {
        if (!krnl_libc::word_try_lock(&f->lock.word)) return -1;
        __atomic_store_n(&f->owner, krnl_libc::t_self, __ATOMIC_RELAXED);
    }
    ++f->depth;
    return 0;
}

void funlockfile(FILE* f) {
    if (--f->depth) return;
    __atomic_store_n(&f->owner, nullptr, __ATOMIC_RELAXED);
    f->lock.unlock();
}

static FILE* new_stream(int fd) {
    auto* f = static_cast<krnl_file*>(calloc(1, sizeof(krnl_file)));
    if (!f) return nullptr;
    f->fd = fd;
    f->unget_ch = -1;
    Guard g(g_streams_lock);
    f->next = g_streams;
    if (g_streams) g_streams->prev = f;
    g_streams = f;
    return f;
}

FILE* fopen(const char* path, const char* mode) {
    if (!path || !mode) return nullptr;
    int flags = O_RDONLY;
    if (mode[0] == 'w') flags = O_WRONLY | O_CREAT | O_TRUNC;
    else if (mode[0] == 'a') flags = O_WRONLY | O_CREAT | O_APPEND;
    else if (mode[0] == 'r' && (mode[1] == '+' || (mode[1] == 'b' && mode[2] == '+'))) flags = O_RDWR;
    const int fd = open(path, flags);
    if (fd < 0) return nullptr;
    FILE* f = new_stream(fd);
    if (!f) close(fd);
    return f;
}

FILE* fdopen(int fd, const char* /*mode*/) {
    return fd < 0 ? nullptr : new_stream(fd);
}

int fclose(FILE* stream) {
    if (!stream) return -1;
    if (!stream->is_std) {
        Guard g(g_streams_lock);
        (stream->prev ? stream->prev->next : g_streams) = stream->next;
        if (stream->next) stream->next->prev = stream->prev;
    }
    int rc;
    {
        StreamGuard g(stream);
        free(stream->rbuf);
        stream->rbuf = nullptr;
        stream->rbuf_cap = stream->rbuf_len = 0;
        rc = close(stream->fd);
    }
    if (!stream->is_std) free(stream);
    return rc;
}

namespace {
constexpr uint32_t kFileBufMin = 4096, kFileBufMax = 65536;

// Explicit seeks, writes and flushes drop buffered input, so re-reads always reach the file.
void file_drop_rbuf(FILE* f) {
    f->rbuf_len = 0;
    if (f->rbuf_cap > kFileBufMin) f->rbuf_cap = kFileBufMin;
}
} // namespace

int fflush(FILE* stream) {
    StreamGuard g(stream);
    if (stream) file_drop_rbuf(stream);
    return 0;
}
int fileno(FILE* stream) { return stream ? stream->fd : -1; }
int setvbuf(FILE* /*stream*/, char* /*buf*/, int /*mode*/, size_t /*size*/) { return 0; }
int feof(FILE* stream) { return (stream && stream->eof) ? 1 : 0; }
int ferror(FILE* stream) { return (stream && stream->err) ? 1 : 0; }
void clearerr(FILE* stream) { if (stream) { stream->eof = false; stream->err = false; } }

int fseek(FILE* stream, long offset, int whence) {
    if (!stream) return -1;
    StreamGuard g(stream);
    int64_t base = 0;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = static_cast<int64_t>(stream->offset);
    else if (whence == SEEK_END) {
        struct stat st{};
        if (fstat(stream->fd, &st) == 0) base = static_cast<int64_t>(st.st_size);
        else base = static_cast<int64_t>(stream->offset);
    } else return -1;
    const int64_t np = base + static_cast<int64_t>(offset);
    if (np < 0) return -1;
    file_drop_rbuf(stream);
    stream->offset = static_cast<uint32_t>(np);
    stream->eof = false;
    stream->unget_ch = -1;
    return 0;
}

long ftell(FILE* stream) {
    if (!stream) return -1L;
    return static_cast<long>(stream->offset);
}

void rewind(FILE* stream) {
    StreamGuard g(stream);
    if (stream) { fseek(stream, 0, SEEK_SET); clearerr(stream); }
}

size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream) {
    if (!ptr || !stream || size == 0 || nmemb == 0) return 0;
    StreamGuard g(stream);
    const size_t want = size * nmemb;
    auto* dst = static_cast<uint8_t*>(ptr);
    size_t done = 0;
    if (stream->unget_ch >= 0 && done < want) {
        dst[done++] = static_cast<uint8_t>(stream->unget_ch);
        stream->unget_ch = -1;
    }
    while (done < want) {
        if (stream->rbuf_len && stream->offset >= stream->rbuf_off &&
            stream->offset - stream->rbuf_off < stream->rbuf_len) {
            const uint32_t at = stream->offset - stream->rbuf_off;
            size_t n = stream->rbuf_len - at;
            if (n > want - done) n = want - done;
            memcpy(dst + done, stream->rbuf + at, n);
            done += n;
            stream->offset += static_cast<uint32_t>(n);
            continue;
        }
        const bool sequential = stream->rbuf_len && stream->offset == stream->rbuf_off + stream->rbuf_len;
        uint32_t cap = stream->rbuf_cap ? stream->rbuf_cap : kFileBufMin;
        if (sequential && cap < kFileBufMax) cap *= 2;
        if (stream->is_std || want - done >= cap) {
            const ssize_t r = read_at(stream->fd, dst + done, want - done, stream->offset);
            if (r <= 0) {
                stream->eof = true;
                break;
            }
            done += static_cast<size_t>(r);
            stream->offset += static_cast<uint32_t>(r);
            continue;
        }
        if (cap != stream->rbuf_cap || !stream->rbuf) {
            auto* nb = static_cast<uint8_t*>(realloc(stream->rbuf, cap));
            if (!nb) {
                const ssize_t r = read_at(stream->fd, dst + done, want - done, stream->offset);
                if (r <= 0) { stream->eof = true; break; }
                done += static_cast<size_t>(r);
                stream->offset += static_cast<uint32_t>(r);
                continue;
            }
            stream->rbuf = nb;
            stream->rbuf_cap = cap;
        }
        const ssize_t r = read_at(stream->fd, stream->rbuf, stream->rbuf_cap, stream->offset);
        if (r <= 0) {
            stream->rbuf_len = 0;
            stream->eof = true;
            break;
        }
        stream->rbuf_off = stream->offset;
        stream->rbuf_len = static_cast<uint32_t>(r);
    }
    return done / size;
}

int fgetc(FILE* stream) {
    unsigned char ch = 0;
    return (fread(&ch, 1, 1, stream) == 1) ? static_cast<int>(ch) : EOF;
}
int getc(FILE* stream) { return fgetc(stream); }
int getchar(void) { return fgetc(stdin); }
int ungetc(int c, FILE* stream) {
    if (!stream || c == EOF) return EOF;
    StreamGuard g(stream);
    stream->unget_ch = static_cast<unsigned char>(c);
    stream->eof = false;
    return c;
}
int fputc(int c, FILE* stream) {
    const unsigned char ch = static_cast<unsigned char>(c);
    return (fwrite(&ch, 1, 1, stream) == 1) ? static_cast<int>(ch) : EOF;
}
int putc(int c, FILE* stream) { return fputc(c, stream); }
int putchar(int c) { return fputc(c, stdout); }
int fputs(const char* s, FILE* stream) {
    if (!s || !stream) return EOF;
    const size_t n = strlen(s);
    return (fwrite(s, 1, n, stream) == n) ? static_cast<int>(n) : EOF;
}

ssize_t write_at(int fd, const void* buf, size_t count, uint32_t offset) {
    if (count == 0) return 0;
    if (const FileRef f = need_file(fd); f && f->kind == OpenFile::kPipe) return pipe_write(fd, buf, count);
    const auto* src = static_cast<const char*>(buf);
    size_t done = 0;
    while (done < count) {
        const size_t rem = count - done;
        if (rem <= sizeof(abi::IpcMsg::data)) {
            abi::Sqe sq = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                        reinterpret_cast<uintptr_t>(src + done),
                                        static_cast<uint32_t>(rem), 0, 2);
            sq.aux[1] = offset + static_cast<uint32_t>(done);
            const int32_t r = ring_call_retry(libc_ring(), sq);
            if (r == abi::kErrAgain) { errno = EAGAIN; return (done > 0) ? static_cast<ssize_t>(done) : -1; }
            if (r <= 0) return (done > 0) ? static_cast<ssize_t>(done) : static_cast<ssize_t>(r);
            done += static_cast<size_t>(r);
        } else if (ensure_libc_shm()) {
            const size_t chunk = (rem > 2048u) ? 2048u : rem;
            memcpy(t_shm_buf + 2048, src + done, chunk);
            abi::Sqe sq = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd), 0,
                                        static_cast<uint32_t>(chunk), 0, 2);
            sq.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
            sq.aux[0] = t_shm_id;
            sq.offset = 2048;
            sq.aux[1] = offset + static_cast<uint32_t>(done);
            const int32_t r = ring_call_retry(libc_ring(), sq);
            if (r == abi::kErrAgain) { errno = EAGAIN; return (done > 0) ? static_cast<ssize_t>(done) : -1; }
            if (r <= 0) return (done > 0) ? static_cast<ssize_t>(done) : static_cast<ssize_t>(r);
            done += static_cast<size_t>(r);
        } else {
            return (done > 0) ? static_cast<ssize_t>(done) : -1;
        }
    }
    return static_cast<ssize_t>(done);
}

size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream) {
    if (!ptr || !stream || size == 0 || nmemb == 0) return 0;
    StreamGuard g(stream);
    const size_t total = size * nmemb;
    file_drop_rbuf(stream);
    const ssize_t w = stream->is_std
        ? write(stream->fd, ptr, total)
        : write_at(stream->fd, ptr, total, stream->offset);
    if (w <= 0) return 0;
    stream->offset += static_cast<uint32_t>(w);
    return static_cast<size_t>(w) / size;
}

char* fgets(char* s, int size, FILE* stream) {
    StreamGuard g(stream);
    if (!s || size <= 1 || !stream || stream->eof) return nullptr;
    const size_t n = fread(s, 1, static_cast<size_t>(size - 1), stream);
    if (n == 0) return nullptr;
    s[n] = '\0';
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '\n') {
            s[i + 1] = '\0';
            if (!stream->is_std && i + 1 < n) {
                stream->offset -= static_cast<uint32_t>(n - (i + 1));
                stream->eof = false;
            }
            break;
        }
    }
    return s;
}

int vfprintf(FILE* stream, const char* fmt, va_list ap) {
    char buf[1024];
    va_list ap2;
    va_copy(ap2, ap);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n <= 0) {
        va_end(ap2);
        return n;
    }
    if (static_cast<size_t>(n) < sizeof(buf)) {
        va_end(ap2);
        fwrite(buf, 1, static_cast<size_t>(n), stream);
        return n;
    }
    char* dyn = static_cast<char*>(malloc(static_cast<size_t>(n) + 1u));
    if (!dyn) {
        va_end(ap2);
        fwrite(buf, 1, sizeof(buf) - 1u, stream);
        return n;
    }
    vsnprintf(dyn, static_cast<size_t>(n) + 1u, fmt, ap2);
    va_end(ap2);
    fwrite(dyn, 1, static_cast<size_t>(n), stream);
    free(dyn);
    return n;
}

int fprintf(FILE* stream, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vfprintf(stream, fmt, ap);
    va_end(ap);
    return n;
}

int vprintf(const char* fmt, va_list ap) {
    return vfprintf(stdout, fmt, ap);
}

int printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}

int remove(const char* path) { return unlink(path); }

void perror(const char* s) {
    if (s && s[0]) fprintf(stderr, "%s: %s\n", s, strerror(errno));
    else fprintf(stderr, "%s\n", strerror(errno));
}

int puts(const char* s) {
    const size_t n = strlen(s);
    StreamGuard g(stdout);
    write(1, s, n);
    const char nl = '\n';
    write(1, &nl, 1);
    return static_cast<int>(n + 1);
}

static bool parse_dotted_ipv4(const char* s, uint32_t* be_out) {
    uint32_t parts[4] = {0, 0, 0, 0};
    int idx = 0;
    bool has_digit = false;
    for (const char* p = s; *p != '\0' && *p != '\n' && *p != '\r'; ++p) {
        if (*p == '.') {
            if (!has_digit || idx >= 3) return false;
            ++idx;
            has_digit = false;
        } else if (*p >= '0' && *p <= '9') {
            parts[idx] = parts[idx] * 10u + static_cast<uint32_t>(*p - '0');
            if (parts[idx] > 255u) return false;
            has_digit = true;
        } else {
            return false;
        }
    }
    if (idx != 3 || !has_digit) return false;
    const uint32_t h = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    *be_out = abi::cpu_to_be32(h);
    return true;
}

int dns_resolve(const char* host, uint32_t* ipv4_be_out) {
    if (!host || !ipv4_be_out || host[0] == '\0') return -1;
    if (parse_dotted_ipv4(host, ipv4_be_out)) return 0;
    const int fd = open("/net/dns", O_RDWR);
    if (fd < 0) return -1;
    char q[80]{};
    const int qn = snprintf(q, sizeof(q), "resolve %s", host);
    if (qn > 0) write(fd, q, static_cast<size_t>(qn));
    char resp[32]{};
    const ssize_t rn = pread(fd, resp, sizeof(resp) - 1, 0); // the answer starts at 0, not after the query
    close(fd);
    if (rn <= 0) return -1;
    resp[rn] = '\0';
    return parse_dotted_ipv4(resp, ipv4_be_out) ? 0 : -1;
}

static int write_ctl_cmd(const char* ctl_path, const char* cmd) {
    const int fd = open(ctl_path, O_WRONLY);
    if (fd < 0) return -1;
    const size_t n = strlen(cmd);
    const ssize_t r = write(fd, cmd, n);
    close(fd);
    return (r > 0) ? 0 : -1;
}

int symlink(const char* target, const char* linkpath) {
    if (!target || !linkpath) return -1;
    if (strncmp(linkpath, "/ext2/", 6) == 0) {
        char cmd[128]{};
        const char* t = (strncmp(target, "/ext2/", 6) == 0) ? (target + 6) : target;
        snprintf(cmd, sizeof(cmd), "symlink %s %s", linkpath + 6, t);
        return write_ctl_cmd("/ext2/.ctl", cmd);
    }
    if (strncmp(linkpath, "/fs/", 4) == 0) {
        char cmd[128]{};
        snprintf(cmd, sizeof(cmd), "symlink %s %s", linkpath + 4, target);
        return write_ctl_cmd("/fs/ctl", cmd);
    }
    return -1;
}

int chmod(const char* path, uint32_t mode) {
    if (!path) return -1;
    char oct[8]{};
    oct[0] = '0';
    oct[1] = static_cast<char>('0' + ((mode >> 6) & 7u));
    oct[2] = static_cast<char>('0' + ((mode >> 3) & 7u));
    oct[3] = static_cast<char>('0' + (mode & 7u));
    oct[4] = '\0';
    if (strncmp(path, "/ext2/", 6) == 0) {
        char cmd[128]{};
        snprintf(cmd, sizeof(cmd), "chmod %s %s", oct, path + 6);
        return write_ctl_cmd("/ext2/.ctl", cmd);
    }
    if (strncmp(path, "/fs/", 4) == 0) {
        char cmd[128]{};
        snprintf(cmd, sizeof(cmd), "chmod %s %s", oct, path + 4);
        return write_ctl_cmd("/fs/ctl", cmd);
    }
    return -1;
}

int fsync(int /*fd*/) {
    sync();
    return 0;
}

void sync(void) {
    (void)write_ctl_cmd("/ext2/.ctl", "sync");
    (void)write_ctl_cmd("/fs/ctl", "sync");
}

char* strchr(const char* s, int c) {
    const char ch = static_cast<char>(c);
    for (; *s != '\0'; ++s) {
        if (*s == ch) return const_cast<char*>(s);
    }
    return (ch == '\0') ? const_cast<char*>(s) : nullptr;
}

char* strtok(char* str, const char* delim) {
    static char* saved = nullptr;
    char* p = str ? str : saved;
    if (!p) return nullptr;
    while (*p != '\0' && strchr(delim, *p) != nullptr) ++p;
    if (*p == '\0') { saved = nullptr; return nullptr; }
    char* tok = p;
    while (*p != '\0' && strchr(delim, *p) == nullptr) ++p;
    if (*p != '\0') {
        *p = '\0';
        saved = p + 1;
    } else {
        saved = nullptr;
    }
    return tok;
}

void qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*)) {
    if (!base || nmemb < 2 || size == 0 || !compar) return;
    auto* bytes = static_cast<uint8_t*>(base);
    auto swap_elem = [&](size_t a, size_t b) {
        uint8_t* pa = bytes + a * size;
        uint8_t* pb = bytes + b * size;
        for (size_t k = 0; k < size; ++k) {
            const uint8_t tmp = pa[k];
            pa[k] = pb[k];
            pb[k] = tmp;
        }
    };
    for (size_t gap = nmemb / 2; gap > 0; gap /= 2) {
        for (size_t i = gap; i < nmemb; ++i) {
            for (size_t j = i; j >= gap && compar(bytes + (j - gap) * size, bytes + j * size) > 0; j -= gap) {
                swap_elem(j - gap, j);
            }
        }
    }
}

int system(const char* command) {
    if (!command) return 1;
    static constexpr char kShMod[] = "sh";
    char args[192]{};
    const int alen = snprintf(args, sizeof(args), "sh -c %s", command);
    if (alen <= 0) return -1;
    abi::Sqe sp = usr::make_sqe(abi::OpCode::kSpawn, 0, reinterpret_cast<uintptr_t>(kShMod),
                                sizeof(kShMod) - 1, 2u, 240);
    sp.aux[0] = reinterpret_cast<uintptr_t>(args);
    sp.aux[1] = static_cast<uint64_t>(alen);
    const int32_t pid = usr::ring_call(libc_ring(), sp);
    if (pid < 0) return -1;
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

int kill(pid_t pid, int sig) {
    if (pid <= 0 || sig <= 0 || sig > 31) { errno = EINVAL; return -1; }
    const int32_t r = call_in_handler(usr::make_sqe(abi::OpCode::kSignal, static_cast<uint32_t>(pid), 0, 0,
                                                    static_cast<uint32_t>(sig), 241));
    if (r < 0) errno = r == abi::kErrPerm ? EPERM : ESRCH;
    return r < 0 ? -1 : 0;
}

int raise(int sig) {
    const int32_t self = call_in_handler(usr::make_sqe(abi::OpCode::kGetId, 0, 0, 0, 1, 0));
    return kill(self, sig);
}

void abort(void) {
    (void)raise(abi::kSigAbrt); // returns if it is ignored or after a handler
    (void)call_in_handler(usr::make_sqe(abi::OpCode::kSigAction, abi::kSigAbrt, abi::kSigDfl, 0, 0, 0));
    (void)raise(abi::kSigAbrt);
    _exit(127);
}

int usleep(uint32_t usec) {
    if (usec == 0) {
        usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 242));
        return 0;
    }
    uint32_t ms = (usec + 999u) / 1000u;
    (void)ring_call_retry(libc_ring(), usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, ms, 242));
    return 0;
}

unsigned int sleep(unsigned int seconds) {
    if (seconds > 0) usleep(seconds * 1000000u);
    return 0;
}

void* mmap(void* /*addr*/, size_t length, int prot, int flags, int /*fd*/, off_t /*offset*/) {
    if (length == 0) return MAP_FAILED;
    const size_t aligned = (length + 4095u) & ~static_cast<size_t>(4095u);
    if (aligned < length || aligned > 0xFFFFFFFFu) { // the length of a request has 32 bits
        errno = ENOMEM;
        return MAP_FAILED;
    }
    uint32_t kprot = 0;
    if (prot & PROT_READ)  kprot |= abi::kProtRead;
    if (prot & PROT_WRITE) kprot |= abi::kProtWrite;
    if (prot & PROT_EXEC)  kprot |= abi::kProtExec;
    // Private anonymous memory is demand-zero: pages are allocated on first touch.
    kprot |= (flags & MAP_SHARED) ? abi::kMapShared : abi::kMapLazy;
    uint64_t va = 0;
    abi::Sqe mp = usr::make_sqe(abi::OpCode::kMap, 0, 0, static_cast<uint32_t>(aligned), kprot, 250);
    mp.aux[0] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(libc_ring(), mp) != 0 || va == 0) return MAP_FAILED;
    return reinterpret_cast<void*>(static_cast<uintptr_t>(va));
}

int munmap(void* addr, size_t length) {
    if (!addr || length == 0) return -1;
    const size_t aligned = (length + 4095u) & ~static_cast<size_t>(4095u);
    abi::Sqe um = usr::make_sqe(abi::OpCode::kUnmap, 0, reinterpret_cast<uintptr_t>(addr),
                                static_cast<uint32_t>(aligned), 0, 251);
    return (usr::ring_call(libc_ring(), um) == 0) ? 0 : -1;
}

int mprotect(void* addr, size_t len, int prot) {
    if (len == 0) return 0;
    const uint32_t flags = (prot & PROT_READ ? abi::kProtRead : 0u) | (prot & PROT_WRITE ? abi::kProtWrite : 0u) | (prot & PROT_EXEC ? abi::kProtExec : 0u);
    const int32_t r = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kProtect, 0, reinterpret_cast<uintptr_t>(addr), static_cast<uint32_t>(len), flags, 252));
    if (r == 0) return 0;
    errno = r == abi::kErrPerm ? EACCES : r == abi::kErrNoMem ? ENOMEM : EINVAL;
    return -1;
}

} // extern "C"
