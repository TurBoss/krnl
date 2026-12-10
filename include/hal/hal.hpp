#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hal {

// Word-size-agnostic types for 32-bit and 64-bit portability.
// PhysAddr is always 64-bit to support 32-bit targets with >4 GiB physical addressing (e.g., Sv32, PAE).
using PhysAddr = uint64_t;
using VirtAddr = uintptr_t;
using Word = uintptr_t;
using CpuId = uint32_t;
using IrqId = uint32_t;

inline constexpr uint32_t kAbiVersion = 1;

// Platform-normalized boot information passed from the pre-loaded HAL to the microkernel.
struct BootInfo {
    uint32_t abi_version;
    uint32_t word_bits;
    CpuId boot_cpu_id;
    uint32_t reserved;
    PhysAddr platform_blob; // e.g., DTB, ACPI RSDP, ARC table, or 0
    uint64_t timer_freq_hz; // Monotonic timer frequency in Hz
    VirtAddr init_user_entry;
    VirtAddr init_user_stack;
    VirtAddr init_user_base;
    size_t   init_user_size;
    const char* arch_name;
    const char* platform_name;
};

// Microkernel callbacks invoked by the HAL on interrupts/syscalls/faults.
struct KernelCallbacks {
    void (*on_timer_tick)();
    intptr_t (*on_syscall)(Word num, Word arg0, Word arg1, Word arg2);
    void (*on_user_fault)(Word cause, VirtAddr pc, VirtAddr fault_addr);
};

// Direct-call operations table exported by the same-privilege HAL.
// Standard-layout with plain function pointers for zero-overhead calls and
// future separate-binary pre-loading.
struct HalOps {
    void (*console_putc)(char c);
    void (*console_write)(const char* str, size_t len);
    uint64_t (*timer_now)();
    void (*timer_set_next)(uint64_t deadline_ticks);
    void (*register_callbacks)(const KernelCallbacks* callbacks);
    bool (*copy_from_user)(void* dst, VirtAddr src_user, size_t len);
    bool (*copy_to_user)(VirtAddr dst_user, const void* src, size_t len);
    void (*enter_user_mode)(VirtAddr entry, VirtAddr user_sp);
    void (*halt)();
    void (*shutdown)();
};

} // namespace hal

// Microkernel entry point invoked by the pre-loaded HAL.
extern "C" [[noreturn]] void ukernel_main(const hal::HalOps& ops,
                                          const hal::BootInfo& boot);
