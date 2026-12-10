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

// Per-task Plan 9-style file descriptor table and preemptive scheduler state.
enum class FdKind : uint8_t {
    kNone = 0,
    kConsole = 1,
    kTicks = 2,
};

struct FdEntry {
    FdKind kind;
    uint32_t flags;
};

enum class TaskState : uint8_t {
    kUnused = 0,
    kRunnable = 1,
    kExited = 2,
};

constexpr size_t kMaxFds = 8;
constexpr size_t kMaxTasks = 4;

struct Task {
    hal::TaskContext ctx;
    FdEntry fds[kMaxFds];
    uint32_t id;
    uint32_t exit_code;
    TaskState state;
};

Task g_tasks[kMaxTasks];
size_t g_task_count = 0;
size_t g_current_idx = 0;
uint32_t g_context_switches = 0;

Task* current_task() {
    return &g_tasks[g_current_idx];
}

void schedule_next() {
    for (size_t step = 1; step <= g_task_count; ++step) {
        const size_t next = (g_current_idx + step) % g_task_count;
        if (g_tasks[next].state == TaskState::kRunnable) {
            if (next != g_current_idx) {
                g_current_idx = next;
                ++g_context_switches;
                g_hal->task_set_current(&g_tasks[g_current_idx].ctx);
            }
            return;
        }
    }

    // No runnable tasks left: clean shutdown.
    kwrite("[ukernel] all user tasks exited (switches=");
    kwrite_uint(g_context_switches);
    kwrite(", timer_ticks=");
    kwrite_uint(g_timer_ticks);
    kwrite("). Shutting down.\n");
    g_hal->shutdown();
    for (;;) {
    }
}

int32_t alloc_fd(Task* t, FdKind kind, uint32_t flags) {
    for (size_t i = 0; i < kMaxFds; ++i) {
        if (t->fds[i].kind == FdKind::kNone) {
            t->fds[i].kind = kind;
            t->fds[i].flags = flags;
            return static_cast<int32_t>(i);
        }
    }
    return abi::kErrNoMem;
}

int32_t handle_open(Task* t, const abi::Sqe& sqe) {
    if (sqe.len == 0 || sqe.len > 64) {
        return abi::kErrInval;
    }
    char path[65];
    if (!g_hal->copy_from_user(path, static_cast<hal::VirtAddr>(sqe.addr), sqe.len)) {
        return abi::kErrPerm;
    }
    path[sqe.len] = '\0';

    if (str_eq(path, sqe.len, "/dev/cons")) {
        return alloc_fd(t, FdKind::kConsole, sqe.op_flags);
    }
    if (str_eq(path, sqe.len, "/dev/ticks")) {
        return alloc_fd(t, FdKind::kTicks, sqe.op_flags);
    }
    return abi::kErrNoEnt;
}

int32_t handle_write(Task* t, const abi::Sqe& sqe) {
    if (sqe.handle >= kMaxFds || t->fds[sqe.handle].kind == FdKind::kNone) {
        return abi::kErrBadFd;
    }
    const FdEntry& fd = t->fds[sqe.handle];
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

int32_t handle_read(Task* t, const abi::Sqe& sqe) {
    if (sqe.handle >= kMaxFds || t->fds[sqe.handle].kind == FdKind::kNone) {
        return abi::kErrBadFd;
    }
    const FdEntry& fd = t->fds[sqe.handle];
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

int32_t handle_close(Task* t, const abi::Sqe& sqe) {
    if (sqe.handle >= kMaxFds || t->fds[sqe.handle].kind == FdKind::kNone) {
        return abi::kErrBadFd;
    }
    t->fds[sqe.handle].kind = FdKind::kNone;
    t->fds[sqe.handle].flags = 0;
    return abi::kErrOk;
}

int32_t dispatch_sqe(Task* t, const abi::Sqe& sqe, bool* exited_out) {
    switch (static_cast<abi::OpCode>(sqe.opcode)) {
        case abi::OpCode::kNop:
            return abi::kErrOk;
        case abi::OpCode::kOpen:
            return handle_open(t, sqe);
        case abi::OpCode::kRead:
            return handle_read(t, sqe);
        case abi::OpCode::kWrite:
            return handle_write(t, sqe);
        case abi::OpCode::kClose:
            return handle_close(t, sqe);
        case abi::OpCode::kExit:
            t->exit_code = sqe.op_flags;
            t->state = TaskState::kExited;
            kwrite("[ukernel] task #");
            kwrite_uint(t->id);
            kwrite(" exited (code=");
            kwrite_uint(t->exit_code);
            kwrite(")\n");
            *exited_out = true;
            return abi::kErrOk;
    }
    return abi::kErrNotImpl;
}

intptr_t handle_ring_enter(hal::VirtAddr ring_user_addr) {
    Task* t = current_task();
    abi::IoRing ring{};
    if (!g_hal->copy_from_user(&ring, ring_user_addr, sizeof(ring))) {
        return abi::kErrPerm;
    }
    if (ring.capacity != abi::kRingCapacity || ring.mask != abi::kRingMask) {
        return abi::kErrInval;
    }

    intptr_t processed = 0;
    bool exited = false;
    while (ring.sq_head != ring.sq_tail && !exited) {
        const uint32_t sq_idx = ring.sq_head & ring.mask;
        const abi::Sqe sqe = ring.sq[sq_idx];
        ++ring.sq_head;

        const int32_t res = dispatch_sqe(t, sqe, &exited);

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
    if (exited) {
        schedule_next();
    }
    return processed;
}

void on_timer_tick() {
    g_timer_ticks = g_timer_ticks + 1;
    g_hal->timer_set_next(g_hal->timer_now() + g_tick_interval);
    schedule_next();
}

intptr_t on_syscall(hal::Word num, hal::Word arg0, hal::Word /*arg1*/, hal::Word /*arg2*/) {
    if (num == static_cast<hal::Word>(abi::Syscall::kRingEnter)) {
        return handle_ring_enter(static_cast<hal::VirtAddr>(arg0));
    }
    return abi::kErrNotImpl;
}

void on_user_fault(hal::Word cause, hal::VirtAddr pc, hal::VirtAddr fault_addr) {
    kwrite("[ukernel] FATAL trap! task=");
    kwrite_uint(current_task()->id);
    kwrite(" cause=");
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

bool spawn_user_task(const hal::BootInfo& boot, uint32_t id, hal::VirtAddr entry) {
    if (g_task_count >= kMaxTasks) {
        return false;
    }
    const hal::PhysAddr stack_pa = g_pmm.alloc_page();
    if (stack_pa == 0) {
        return false;
    }
    const hal::VirtAddr stack_va = boot.dynamic_user_base + static_cast<hal::VirtAddr>(g_task_count) * boot.page_size;
    if (!g_hal->mmu_map_user_page(stack_va, stack_pa, hal::kMapRead | hal::kMapWrite)) {
        return false;
    }

    Task& t = g_tasks[g_task_count++];
    t.id = id;
    t.exit_code = 0;
    t.state = TaskState::kRunnable;
    for (size_t i = 0; i < kMaxFds; ++i) {
        t.fds[i].kind = FdKind::kNone;
        t.fds[i].flags = 0;
    }
    g_hal->task_init_context(&t.ctx, entry, stack_va + boot.page_size - 16, id);
    kwrite("[ukernel] spawned task #");
    kwrite_uint(id);
    kwrite(" stack_va=");
    kwrite_hex(stack_va);
    kwrite(" -> pa=");
    kwrite_hex(stack_pa);
    kwrite("\n");
    return true;
}

} // namespace

extern "C" [[noreturn]] void ukernel_main(const hal::HalOps& ops,
                                          const hal::BootInfo& boot) {
    g_hal = &ops;
    g_tick_interval = abi::divmod_u64_u32(boot.timer_freq_hz, 100);

    kwrite("[ukernel] krnl booting on ");
    kwrite(boot.arch_name);
    kwrite(" (");
    kwrite_uint(boot.word_bits);
    kwrite("-bit) / ");
    kwrite(boot.platform_name);
    kwrite("\n");

    g_pmm.init(boot.mem_regions, boot.mem_region_count);
    kwrite("[ukernel] pmm: regions=");
    kwrite_uint(boot.mem_region_count);
    kwrite(" usable_kib=");
    kwrite_uint(g_pmm.total_usable_bytes() >> 10);
    kwrite(" free_pages=");
    kwrite_uint(g_pmm.free_pages());
    kwrite("\n");

    // Spawn two concurrent user-mode tasks with dynamically allocated 4 KiB stacks.
    spawn_user_task(boot, 0, boot.init_user_entry);
    spawn_user_task(boot, 1, boot.init_user_entry);

    g_current_idx = 0;
    ops.task_set_current(&g_tasks[0].ctx);
    ops.register_callbacks(&g_callbacks);
    ops.timer_set_next(ops.timer_now() + g_tick_interval);

    kwrite("[ukernel] starting preemptive multi-tasking...\n");
    ops.task_run_current();

    for (;;) {
    }
}
