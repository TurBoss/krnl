#include "abi/ring.hpp"
#include "abi/syscall.hpp"
#include "hal/hal.hpp"
#include "pmm.hpp"

namespace {

const hal::HalOps* g_hal = nullptr;
ukernel::Pmm g_pmm;
uint64_t g_tick_interval = 0;
volatile uint64_t g_timer_ticks = 0;

void kwrite(const char* s) {
    size_t len = 0;
    while (s[len] != '\0') {
        ++len;
    }
    g_hal->console_write(s, len);
}

void kwrite_uint(uint64_t value) {
    char buf[21];
    size_t i = 0;
    if (value == 0) {
        g_hal->console_putc('0');
        return;
    }
    while (value > 0) {
        uint32_t rem = 0;
        value = abi::divmod_u64_u32(value, 10, &rem);
        buf[i++] = static_cast<char>('0' + rem);
    }
    while (i > 0) {
        g_hal->console_putc(buf[--i]);
    }
}

void kwrite_hex(uint64_t value) {
    static constexpr char kHex[] = "0123456789abcdef";
    kwrite("0x");
    bool started = false;
    for (int shift = 60; shift >= 0; shift -= 4) {
        uint8_t nibble = static_cast<uint8_t>((value >> shift) & 0xf);
        if (nibble != 0 || started || shift == 0) {
            g_hal->console_putc(kHex[nibble]);
            started = true;
        }
    }
}

bool str_eq(const char* a, size_t a_len, const char* b) {
    size_t i = 0;
    while (i < a_len && b[i] != '\0') {
        if (a[i] != b[i]) {
            return false;
        }
        ++i;
    }
    return i == a_len && b[i] == '\0';
}

// Minimal per-process Plan 9-style file descriptor table.
enum class FdKind : uint8_t {
    kNone = 0,
    kConsole = 1,
    kTicks = 2,
};

struct FdEntry {
    FdKind kind;
    uint32_t flags;
};

constexpr size_t kMaxFds = 16;
FdEntry g_fds[kMaxFds];

int32_t alloc_fd(FdKind kind, uint32_t flags) {
    for (size_t i = 0; i < kMaxFds; ++i) {
        if (g_fds[i].kind == FdKind::kNone) {
            g_fds[i].kind = kind;
            g_fds[i].flags = flags;
            return static_cast<int32_t>(i);
        }
    }
    return abi::kErrNoMem;
}

int32_t handle_open(const abi::Sqe& sqe) {
    if (sqe.len == 0 || sqe.len > 64) {
        return abi::kErrInval;
    }
    char path[65];
    if (!g_hal->copy_from_user(path, static_cast<hal::VirtAddr>(sqe.addr), sqe.len)) {
        return abi::kErrPerm;
    }
    path[sqe.len] = '\0';

    if (str_eq(path, sqe.len, "/dev/cons")) {
        return alloc_fd(FdKind::kConsole, sqe.op_flags);
    }
    if (str_eq(path, sqe.len, "/dev/ticks")) {
        return alloc_fd(FdKind::kTicks, sqe.op_flags);
    }
    return abi::kErrNoEnt;
}

int32_t handle_write(const abi::Sqe& sqe) {
    if (sqe.handle >= kMaxFds || g_fds[sqe.handle].kind == FdKind::kNone) {
        return abi::kErrBadFd;
    }
    const FdEntry& fd = g_fds[sqe.handle];
    if ((fd.flags & abi::kOpenWrite) == 0) {
        return abi::kErrPerm;
    }
    if (fd.kind != FdKind::kConsole) {
        return abi::kErrInval;
    }

    char buf[128];
    uint32_t remaining = sqe.len;
    uint64_t user_ptr = sqe.addr;
    while (remaining > 0) {
        size_t chunk = remaining > sizeof(buf) ? sizeof(buf) : remaining;
        if (!g_hal->copy_from_user(buf, static_cast<hal::VirtAddr>(user_ptr), chunk)) {
            return abi::kErrPerm;
        }
        g_hal->console_write(buf, chunk);
        user_ptr += chunk;
        remaining -= static_cast<uint32_t>(chunk);
    }
    return static_cast<int32_t>(sqe.len);
}

int32_t handle_read(const abi::Sqe& sqe) {
    if (sqe.handle >= kMaxFds || g_fds[sqe.handle].kind == FdKind::kNone) {
        return abi::kErrBadFd;
    }
    const FdEntry& fd = g_fds[sqe.handle];
    if ((fd.flags & abi::kOpenRead) == 0) {
        return abi::kErrPerm;
    }
    if (fd.kind == FdKind::kTicks) {
        if (sqe.len < sizeof(uint64_t)) {
            return abi::kErrInval;
        }
        uint64_t ticks = g_timer_ticks;
        if (!g_hal->copy_to_user(static_cast<hal::VirtAddr>(sqe.addr), &ticks, sizeof(ticks))) {
            return abi::kErrPerm;
        }
        return static_cast<int32_t>(sizeof(ticks));
    }
    return abi::kErrNotImpl;
}

int32_t handle_close(const abi::Sqe& sqe) {
    if (sqe.handle >= kMaxFds || g_fds[sqe.handle].kind == FdKind::kNone) {
        return abi::kErrBadFd;
    }
    g_fds[sqe.handle].kind = FdKind::kNone;
    g_fds[sqe.handle].flags = 0;
    return abi::kErrOk;
}

int32_t dispatch_sqe(const abi::Sqe& sqe) {
    switch (static_cast<abi::OpCode>(sqe.opcode)) {
        case abi::OpCode::kNop:
            return abi::kErrOk;
        case abi::OpCode::kOpen:
            return handle_open(sqe);
        case abi::OpCode::kRead:
            return handle_read(sqe);
        case abi::OpCode::kWrite:
            return handle_write(sqe);
        case abi::OpCode::kClose:
            return handle_close(sqe);
        case abi::OpCode::kExit:
            kwrite("[ukernel] user process exited (code=");
            kwrite_uint(sqe.op_flags);
            kwrite(", timer_ticks=");
            kwrite_uint(g_timer_ticks);
            kwrite("). Shutting down.\n");
            g_hal->shutdown();
            for (;;) {
            }
    }
    return abi::kErrNotImpl;
}

intptr_t handle_ring_enter(hal::VirtAddr ring_user_addr) {
    abi::IoRing ring{};
    if (!g_hal->copy_from_user(&ring, ring_user_addr, sizeof(ring))) {
        return abi::kErrPerm;
    }
    if (ring.capacity != abi::kRingCapacity || ring.mask != abi::kRingMask) {
        return abi::kErrInval;
    }

    intptr_t processed = 0;
    while (ring.sq_head != ring.sq_tail) {
        const uint32_t sq_idx = ring.sq_head & ring.mask;
        const abi::Sqe sqe = ring.sq[sq_idx];
        ++ring.sq_head;

        const int32_t res = dispatch_sqe(sqe);

        const uint32_t cq_idx = ring.cq_tail & ring.mask;
        ring.cq[cq_idx] = abi::Cqe{
            .user_data = sqe.user_data,
            .result = res,
            .flags = 0,
        };
        ++ring.cq_tail;
        ++processed;
    }

    if (!g_hal->copy_to_user(ring_user_addr, &ring, sizeof(ring))) {
        return abi::kErrPerm;
    }
    return processed;
}

void on_timer_tick() {
    g_timer_ticks = g_timer_ticks + 1;
    g_hal->timer_set_next(g_hal->timer_now() + g_tick_interval);
}

intptr_t on_syscall(hal::Word num, hal::Word arg0, hal::Word /*arg1*/, hal::Word /*arg2*/) {
    if (num == static_cast<hal::Word>(abi::Syscall::kRingEnter)) {
        return handle_ring_enter(static_cast<hal::VirtAddr>(arg0));
    }
    return abi::kErrNotImpl;
}

void on_user_fault(hal::Word cause, hal::VirtAddr pc, hal::VirtAddr fault_addr) {
    kwrite("[ukernel] FATAL trap! cause=");
    kwrite_hex(cause);
    kwrite(" pc=");
    kwrite_hex(pc);
    kwrite(" addr=");
    kwrite_hex(fault_addr);
    kwrite("\n");
    g_hal->shutdown();
}

const hal::KernelCallbacks g_callbacks{
    .on_timer_tick = on_timer_tick,
    .on_syscall = on_syscall,
    .on_user_fault = on_user_fault,
};

} // namespace

extern "C" [[noreturn]] void ukernel_main(const hal::HalOps& ops,
                                          const hal::BootInfo& boot) {
    g_hal = &ops;
    // 100 Hz timer tick (10 ms interval).
    g_tick_interval = abi::divmod_u64_u32(boot.timer_freq_hz, 100);

    kwrite("[ukernel] krnl booting on ");
    kwrite(boot.arch_name);
    kwrite(" (");
    kwrite_uint(boot.word_bits);
    kwrite("-bit) / ");
    kwrite(boot.platform_name);
    kwrite("\n");

    kwrite("[ukernel] boot cpu=");
    kwrite_uint(boot.boot_cpu_id);
    kwrite(" timer_hz=");
    kwrite_uint(boot.timer_freq_hz);
    kwrite(" user_entry=");
    kwrite_hex(boot.init_user_entry);
    kwrite("\n");

    g_pmm.init(boot.mem_regions, boot.mem_region_count);
    kwrite("[ukernel] pmm: regions=");
    kwrite_uint(boot.mem_region_count);
    kwrite(" usable_kib=");
    kwrite_uint(g_pmm.total_usable_bytes() >> 10);
    kwrite(" free_pages=");
    kwrite_uint(g_pmm.free_pages());
    kwrite("\n");

    const hal::PhysAddr dyn_pa = g_pmm.alloc_page();
    if (dyn_pa != 0 && ops.mmu_map_user_page(boot.dynamic_user_base, dyn_pa,
                                             hal::kMapRead | hal::kMapWrite)) {
        kwrite("[ukernel] mapped dyn user page va=");
        kwrite_hex(boot.dynamic_user_base);
        kwrite(" -> pa=");
        kwrite_hex(dyn_pa);
        kwrite("\n");
    }

    ops.register_callbacks(&g_callbacks);
    ops.timer_set_next(ops.timer_now() + g_tick_interval);

    kwrite("[ukernel] entering U-mode user process...\n");
    ops.enter_user_mode(boot.init_user_entry, boot.init_user_stack);

    for (;;) {
    }
}
