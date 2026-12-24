// PowerPC 32-bit Mac99: the Open Firmware device tree flattened into memory Open Firmware claims for it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// start.S calls hal_prom_init while Open Firmware still runs, at the address the loader put the kernel, before it
// relocates the kernel and leaves Open Firmware. Built position independent: start.S moves this file's GOT to the
// load address around the call; nothing outside this file is called.

#include <stddef.h>
#include <stdint.h>

#include "../../common/ofw_fdt.h"

// For hal_main; in .data, which start.S carries along when it relocates the kernel (.bss is cleared after)
extern "C" {
__attribute__((section(".data"))) uint32_t hal_prom_fdt_phys = 0;
__attribute__((section(".data"))) uint32_t hal_prom_fdt_size = 0;
__attribute__((section(".data"))) uint32_t hal_prom_fdt_tried = 0; // largest buffer tried, 0: no device tree
}

namespace {

using Cell = uint32_t;
using OfEntry = void (*)(Cell* args);

constexpr uint32_t kFirstBuf = 64u * 1024, kMaxBuf = 8u * 1024 * 1024, kMaxTries = 8;
constexpr uint32_t kLowReserved = 0x5000; // vectors and start.S's relocation trampoline at 0x4000

Cell cell(const void* p) { return static_cast<Cell>(reinterpret_cast<uintptr_t>(p)); }

// claim (IEEE 1275 6.3.2.6): align 0 asks for exactly virt; -1 when Open Firmware has no such memory
uint32_t of_claim(OfEntry of, uint32_t virt, uint32_t size, uint32_t align) {
    Cell a[7] = {cell("claim"), 3, 1, virt, size, align, static_cast<Cell>(-1)};
    of(a);
    return a[6];
}

void of_release(OfEntry of, uint32_t virt, uint32_t size) {
    Cell a[5] = {cell("release"), 2, 0, virt, size};
    of(a);
}

// Where start.S will not write: below 128 MiB (the kernel's first BAT), outside the low pages and the kernel
bool usable(uint32_t base, uint32_t size, uint32_t kern_lo, uint32_t kern_hi) {
    const uint64_t end = uint64_t{base} + size;
    return base != ~0u && base >= kLowReserved && end <= (128u << 20) && (end <= kern_lo || base >= kern_hi);
}

// Memory for size bytes: right after the kernel if free, else anywhere Open Firmware has; ~0u without
uint32_t claim(OfEntry of, uint32_t size, uint32_t kern_lo, uint32_t kern_hi) {
    if (usable(kern_hi, size, kern_lo, kern_hi) && of_claim(of, kern_hi, size, 0) == kern_hi) return kern_hi;
    uint32_t bad[kMaxTries], nbad = 0, got = ~0u;
    while (nbad < kMaxTries) {
        const uint32_t b = of_claim(of, 0, size, 4096);
        if (b == ~0u) break;
        if (usable(b, size, kern_lo, kern_hi)) {
            got = b;
            break;
        }
        bad[nbad++] = b; // kept claimed so that Open Firmware offers other memory next
    }
    while (nbad) of_release(of, bad[--nbad], size);
    return got;
}

} // namespace

// of: the client interface entry; [kern_lo, kern_hi): where start.S puts the kernel and its stacks
extern "C" void hal_prom_init(uint32_t of, uint32_t kern_lo, uint32_t kern_hi) {
    const OfEntry entry = reinterpret_cast<OfEntry>(static_cast<uintptr_t>(of));
    Cell root[5] = {cell("finddevice"), 1, 1, cell("/"), static_cast<Cell>(-1)};
    entry(root);
    if (root[4] == static_cast<Cell>(-1) || root[4] == 0) return;
    // A buffer too small fails as a whole: double it until the tree fits, never cut it
    for (uint32_t size = kFirstBuf; size <= kMaxBuf; size *= 2u) {
        hal_prom_fdt_tried = size;
        const uint32_t base = claim(entry, size, kern_lo, kern_hi);
        if (base == ~0u) return;
        const uint32_t n = hal::ofw::flatten_to_fdt<Cell>(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(base)), size,
                                                          [entry](Cell* a) { entry(a); });
        if (n) {
            hal_prom_fdt_phys = base, hal_prom_fdt_size = n;
            return;
        }
        of_release(entry, base, size);
    }
}
