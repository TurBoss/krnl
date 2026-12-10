#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hal {

// Word-size-agnostic types for 32-bit and 64-bit portability.
using PhysAddr = uint64_t;
using VirtAddr = uintptr_t;
using Word = uintptr_t;
using CpuId = uint32_t;
using IrqId = uint32_t;

inline constexpr uint32_t kAbiVersion = 4;
inline constexpr size_t kMaxMemRegions = 16;

enum MemRegionKind : uint32_t {
    kMemUsable   = 1,
    kMemReserved = 2,
    kMemMmio     = 3,
};

enum MapFlags : uint32_t {
    kMapRead  = 1u << 0,
    kMapWrite = 1u << 1,
    kMapExec  = 1u << 2,
};

struct MemRegion {
    PhysAddr base;
    uint64_t size;
    uint32_t kind;
    uint32_t reserved;
};

// Opaque, arch-independent storage for a user task's saved register state.
struct alignas(16) TaskContext {
    uint8_t storage[320];
};

// Platform-normalized boot information passed from the pre-loaded HAL to the microkernel.
struct BootInfo {
    uint32_t abi_version;
    uint32_t word_bits;
    CpuId boot_cpu_id;
    uint32_t page_size;
    PhysAddr platform_blob;
    uint64_t timer_freq_hz;
    VirtAddr init_user_entry;
    VirtAddr init_user_stack;
    VirtAddr init_user_base;
    size_t   init_user_size;
    VirtAddr dynamic_user_base;
    size_t   dynamic_user_size;
    const MemRegion* mem_regions;
    uint32_t mem_region_count;
    uint32_t cpu_count;
    const char* arch_name;
    const char* platform_name;
};

// Microkernel callbacks invoked by the HAL on interrupts/syscalls/faults.
struct KernelCallbacks {
    void (*on_timer_tick)();
    intptr_t (*on_syscall)(Word num, Word arg0, Word arg1, Word arg2);
    void (*on_user_fault)(Word cause, VirtAddr pc, VirtAddr fault_addr);
    void (*on_ipi)(CpuId cpu_id);
};

// Direct-call operations table exported by the same-privilege HAL.
struct HalOps {
    void (*console_putc)(char c);
    void (*console_write)(const char* str, size_t len);
    uint64_t (*timer_now)();
    void (*timer_set_next)(uint64_t deadline_ticks);
    void (*register_callbacks)(const KernelCallbacks* callbacks);
    bool (*mmu_map_user_page)(VirtAddr va, PhysAddr pa, uint32_t flags);
    bool (*copy_from_user)(void* dst, VirtAddr src_user, size_t len);
    bool (*copy_to_user)(VirtAddr dst_user, const void* src, size_t len);
    void (*task_init_context)(TaskContext* ctx, VirtAddr entry, VirtAddr user_sp, Word arg0);
    void (*task_set_current)(TaskContext* ctx);
    void (*task_run_current)();
    bool (*cpu_start)(CpuId target_cpu, void (*entry)(CpuId cpu_id));
    void (*ipi_send)(CpuId target_cpu);
    void (*cpu_idle)();
    void (*halt)();
    void (*shutdown)();
};

} // namespace hal

extern "C" [[noreturn]] void ukernel_main(const hal::HalOps& ops,
                                          const hal::BootInfo& boot);
