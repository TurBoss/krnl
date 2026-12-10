#pragma once

#include <stddef.h>
#include <stdint.h>

namespace abi {

inline constexpr uint32_t kRingCapacity = 16; // Power of two
inline constexpr uint32_t kRingMask = kRingCapacity - 1;

// Minimal syscall numbers (passed in arch syscall register).
enum class Syscall : uint32_t {
    kRingEnter = 1, // arg0 = user ring addr, arg1 = flags
};

// Plan 9-style uniform operations + multi-server IPC opcodes submitted via SQ.
enum class OpCode : uint8_t {
    kNop            = 0,
    kOpen           = 1, // addr = path ptr, len = path len, op_flags = OpenFlags -> result = fd
    kRead           = 2, // handle = fd, addr = buf ptr, len = max bytes, offset = offset -> result = bytes read
    kWrite          = 3, // handle = fd, addr = buf ptr, len = bytes, offset = offset -> result = bytes written
    kClose          = 4, // handle = fd -> result = 0
    kExit           = 5, // op_flags = exit code
    kServe          = 6, // addr = service path, len = path len -> result = endpoint handle
    kIpcRecv        = 7, // handle = endpoint, addr = IpcMsg* buf, len = sizeof(IpcMsg) -> result = bytes or kErrAgain
    kIpcReply       = 8, // handle = req_id, op_flags = status -> result = 0
    kHwConsoleWrite = 9, // capability-gated raw console output (cons-srv only)
};

enum OpenFlags : uint32_t {
    kOpenRead  = 1u << 0,
    kOpenWrite = 1u << 1,
};

enum ErrCode : int32_t {
    kErrOk       = 0,
    kErrInval    = -1,
    kErrNoEnt    = -2,
    kErrBadFd    = -3,
    kErrPerm     = -4,
    kErrNoMem    = -5,
    kErrNotImpl  = -6,
    kErrAgain    = -7,
};

// Fixed-width IPC message delivered from microkernel to a user-space Plan 9 server.
struct IpcMsg {
    uint32_t req_id;
    uint32_t client_id;
    uint32_t op;
    uint32_t len;
    char     data[128];
};

// Fixed-width 64-byte Submission Queue Entry (identical layout on 32-bit and 64-bit).
struct alignas(64) Sqe {
    uint8_t  opcode;
    uint8_t  flags;
    uint16_t reserved;
    uint32_t handle;
    uint64_t offset;
    uint64_t addr;
    uint32_t len;
    uint32_t op_flags;
    uint64_t user_data;
    uint64_t aux[3];
};

static_assert(sizeof(Sqe) == 64, "Sqe must be 64 bytes");

// Fixed-width 16-byte Completion Queue Entry (identical layout on 32-bit and 64-bit).
struct alignas(16) Cqe {
    uint64_t user_data;
    int32_t  result;
    uint32_t flags;
};

static_assert(sizeof(Cqe) == 16, "Cqe must be 16 bytes");

// Shared-memory Submission/Completion Ring between user process and microkernel.
struct alignas(64) IoRing {
    uint32_t sq_head; // Updated by kernel (consumer)
    uint32_t sq_tail; // Updated by user (producer)
    uint32_t cq_head; // Updated by user (consumer)
    uint32_t cq_tail; // Updated by kernel (producer)
    uint32_t capacity;
    uint32_t mask;
    uint32_t reserved[10];
    Sqe sq[kRingCapacity];
    Cqe cq[kRingCapacity];
};

inline uint32_t atomic_load_acq(const uint32_t* ptr) {
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}

inline void atomic_store_rel(uint32_t* ptr, uint32_t val) {
    __atomic_store_n(ptr, val, __ATOMIC_RELEASE);
}

} // namespace abi
