# krnl Coding Style

## Language & Portability
- **Freestanding C++20**: Compiled with `-ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -Wall -Wextra -Werror`.
- **Fixed-width types**: Use explicit fixed-width types (`uint8_t`, `uint16_t`, `uint32_t`, `uint64_t`, `int32_t`, `uintptr_t`, `size_t`, `ssize_t`) so 32-bit and 64-bit targets share identical ABI layouts.
- **Floating point**:
  - Kernel (`kern/`) and HAL (`hal/`) are strictly soft-float / no-FP.
  - User space (`user/`, `gpu/`, `blk/`, `net/`, `fs/`, `hid/`, `srv/`) uses hardware floating-point (`float`/`double`, `user/common/math.h`) with per-task FPU/SIMD context save/restore in every HAL.
- **User-space APIs**:
  - Normal user utilities and examples use the POSIX C API (`include/libc/*`, `libc.a`), including batched `readfile()`/`writefile()` for small/attribute file I/O.
  - System servers and hardware drivers may use `abi::IoRing` (`user/common/ring_client.h`) directly for zero-copy SHM rings and IPC.

## Declarations & Formatting
- **Group consecutive identical-type variable initializations on one line** when clear and readable (scalar types; avoid mixing pointer declarators like `T* a, b;` where `*` binds to the declarator):
  ```cpp
  // Prefer:
  uint64_t lines = 0, words = 0, bytes = 0;
  uint32_t lo = 0, hi = 0;

  // Avoid:
  uint64_t lines = 0;
  uint64_t words = 0;
  uint64_t bytes = 0;
  ```
- **Indentation**: 4 spaces, no tabs (except Makefiles).
- **Braces & control flow**: K&R opening braces on the same line; single-line `if (...) return ...;` / `break;` / `continue;` allowed for concise guards.
- **Constants & namespaces**: Prefer `constexpr` over `#define` in C++ code; keep file-local helpers in anonymous `namespace { ... }`.
- **Zero warnings**: All 6 architectures (`riscv64`, `aarch64`, `x86`, `x86_64`, `ppc32`, `mips64`) must compile cleanly with `-Wall -Wextra -Werror`.
