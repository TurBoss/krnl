// The machine as the AML interpreter sees it: memory, ports, PCI configuration, embedded controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/acpi-srv/hardware.h"
#include "abi/acpi.h"
#include "abi/pci.h"

namespace acpi {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kTimerHz = 3579545;
void (*g_notify)(const Node* n, uint64_t value) = nullptr;

#if defined(__i386__) || defined(__x86_64__)
constexpr bool kHavePorts = true;
uint32_t port_in(uint16_t p, uint32_t bytes) {
    uint32_t v = 0;
    if (bytes == 1) asm volatile("inb %1, %b0" : "=a"(v) : "Nd"(p), "0"(0));
    else if (bytes == 2) asm volatile("inw %1, %w0" : "=a"(v) : "Nd"(p), "0"(0));
    else asm volatile("inl %1, %0" : "=a"(v) : "Nd"(p));
    return v;
}
void port_out(uint16_t p, uint32_t bytes, uint32_t v) {
    if (bytes == 1) asm volatile("outb %b0, %1" : : "a"(v), "Nd"(p));
    else if (bytes == 2) asm volatile("outw %w0, %1" : : "a"(v), "Nd"(p));
    else asm volatile("outl %0, %1" : : "a"(v), "Nd"(p));
}
#else
constexpr bool kHavePorts = false;
uint32_t port_in(uint16_t, uint32_t) { return 0; }
void port_out(uint16_t, uint32_t, uint32_t) {}
#endif

// Interrupt controllers and PCI configuration ports belong to the kernel, but not the trigger modes of the 8259A
// (0x4D0, 0x4D1), which the firmware sets with the interrupt links.
bool kernel_port(uint64_t p) {
    return (p & ~1ull) == 0x20 || (p & ~1ull) == 0xA0 || (p & ~7ull) == 0xCF8;
}

template <class T> void touch(uint8_t* p, bool write, uint64_t* v) {
    if (write) *reinterpret_cast<volatile T*>(p) = static_cast<T>(*v);
    else *v = *reinterpret_cast<volatile T*>(p);
}

} // namespace

bool Hardware::init(void (*notify)(const Node* n, uint64_t value)) {
    g_notify = notify;
    m_.ctx = this;
    m_.access = access;
    m_.sleep_us = [](void* c, uint64_t us) { static_cast<Hardware*>(c)->sleep_us(us); };
    m_.time_100ns = [](void* c) { return static_cast<Hardware*>(c)->uptime_ms() * 10'000; };
    m_.notify = [](void*, const Node* n, uint64_t v) { g_notify(n, v); };
    m_.global_lock = [](void* c, bool take) { static_cast<Hardware*>(c)->global_lock(take); };
    time_fd_ = usr::p9_open(ring_, "/dev/time", abi::kOpenRead);
    ports_ = kHavePorts && usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, 5, 10)) == 0;
    return true;
}

const uint8_t* Hardware::map(uint64_t addr, uint64_t bytes) {
    for (const Window& w : windows_) if (addr >= w.base && addr - w.base < w.len && bytes <= w.len - (addr - w.base)) return w.va + (addr - w.base);
    Window w{addr & ~(kPage - 1), 0, nullptr};
    w.len = ((addr + bytes + kPage - 1) & ~(kPage - 1)) - w.base;
    uint64_t va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&va), sizeof(va), abi::kDevMapPhys, 11);
    q.aux[0] = w.base, q.aux[1] = w.len;
    if (usr::ring_call(ring_, q) < 0) return nullptr;
    w.va = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
    if (!windows_.push(w)) return nullptr;
    return w.va + (addr - w.base);
}

void Hardware::set_fadt(const Fadt& f) {
    fadt_ = f;
    // FACS: the lock shared with the firmware is at offset 16.
    if (f.facs) lock_word_ = reinterpret_cast<uint32_t*>(const_cast<uint8_t*>(map(f.facs + 16, 4)));
}

bool Hardware::access(void* ctx, Space space, uint64_t addr, uint32_t bytes, bool write, uint64_t* v) {
    Hardware& h = *static_cast<Hardware*>(ctx);
    switch (space) {
    case kSystemMemory: return h.memory(addr, bytes, write, v);
    case kSystemIo: return h.port(addr, bytes, write, v);
    case kPciConfig: return h.pci(addr, bytes, write, v);
    case kEmbeddedControl: {
        uint64_t r = 0;
        for (uint32_t i = 0; i < bytes; ++i) {
            uint8_t b = static_cast<uint8_t>(*v >> (8 * i));
            if (!h.ec.access(h.m_, addr + i, write, &b)) return false;
            r |= static_cast<uint64_t>(b) << (8 * i);
        }
        if (!write) *v = r;
        return true;
    }
    default: return false;
    }
}

bool Hardware::memory(uint64_t addr, uint32_t bytes, bool write, uint64_t* v) {
    auto* const p = const_cast<uint8_t*>(map(addr, bytes));
    if (!p) return false;
    if (bytes > 1 && (addr & (bytes - 1))) {
        uint64_t r = 0;
        for (uint32_t i = 0; i < bytes; ++i) {
            uint64_t b = *v >> (8 * i) & 0xFF;
            touch<uint8_t>(p + i, write, &b);
            r |= b << (8 * i);
        }
        if (!write) *v = r;
        return true;
    }
    switch (bytes) {
    case 1: touch<uint8_t>(p, write, v); break;
    case 2: touch<uint16_t>(p, write, v); break;
    case 4: touch<uint32_t>(p, write, v); break;
    default: touch<uint64_t>(p, write, v); break;
    }
    return true;
}

bool Hardware::port(uint64_t addr, uint32_t bytes, bool write, uint64_t* v) {
    if (!ports_ || addr > 0xFFFF || bytes > 4) return false;
    if (write) {
        if (kernel_port(addr)) return false;
        port_out(static_cast<uint16_t>(addr), bytes, static_cast<uint32_t>(*v));
    } else {
        *v = port_in(static_cast<uint16_t>(addr), bytes);
    }
    return true;
}

// Segment 0 only: the kernel has no configuration access to others.
bool Hardware::pci(uint64_t addr, uint32_t bytes, bool write, uint64_t* v) {
    if (addr >> 32 || (addr & 3) + bytes > 4) return false;
    const uint32_t bdf = static_cast<uint32_t>(addr >> 16) & 0xFFFF, reg = static_cast<uint32_t>(addr) & 0xFFFC, shift = (addr & 3) * 8;
    const uint32_t mask = (bytes == 4 ? ~0u : (1u << (8 * bytes)) - 1) << shift;
    if (write) {
        abi::PciCfgWrite w{};
        w.mask = mask, w.value = static_cast<uint32_t>(*v) << shift;
        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&w), sizeof(w), abi::kDevMapPciCfgWrite, 12);
        q.aux[0] = bdf, q.aux[1] = reg;
        const int32_t rc = usr::ring_call(ring_, q);
        return rc == 0 || rc == abi::kErrNoEnt; // to an absent function
    }
    uint32_t r = ~0u; // an absent function
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&r), sizeof(r), 4, 12);
    q.aux[0] = bdf, q.aux[1] = reg;
    const int32_t rc = usr::ring_call(ring_, q);
    if (rc < 0 && rc != abi::kErrNoEnt) return false;
    *v = (r & mask) >> shift;
    return true;
}

uint64_t Hardware::uptime_ms() {
    char b[96]{};
    const int32_t n = time_fd_ < 0 ? 0 : usr::p9_read(ring_, time_fd_, b, sizeof(b) - 1);
    for (int32_t i = 0; i + 10 < n; ++i) {
        if (__builtin_memcmp(b + i, "uptime_ms=", 10)) continue;
        uint64_t v = 0;
        for (int32_t j = i + 10; b[j] >= '0' && b[j] <= '9'; ++j) v = v * 10 + static_cast<uint64_t>(b[j] - '0');
        return v;
    }
    return 0;
}

// Short waits on the power management timer, as the kernel sleeps in steps of 10 ms.
void Hardware::sleep_us(uint64_t us) {
    uint64_t start = 0, now = 0;
    const Block& t = fadt_.pm_timer;
    if (us < 2000 && t.len && access(this, static_cast<Space>(t.space), t.addr, 4, false, &start)) {
        const uint32_t ticks = static_cast<uint32_t>(us) * (kTimerHz / 1000) / 1000 + 1;
        for (uint32_t i = 0; i < 1'000'000; ++i) {
            if (!access(this, static_cast<Space>(t.space), t.addr, 4, false, &now) || ((now - start) & 0xFFFFFF) >= ticks) return;
        }
    }
    const uint32_t ms = static_cast<uint32_t>(us / 1000);
    usr::sleep_ms(ring_, ms ? ms : 1);
}

void Hardware::global_lock(bool take) {
    constexpr uint32_t kPending = 1, kOwned = 2, kRelease = 1u << 2;
    if (!lock_word_) return;
    if (take && lock_depth_++) return;
    if (!take && (!lock_depth_ || --lock_depth_)) return;
    // The firmware may hold it: ask for it and look again, for 2 s at most.
    for (uint32_t i = 0; i < 200; ++i) {
        uint32_t old = __atomic_load_n(lock_word_, __ATOMIC_ACQUIRE), next = 0;
        do next = take ? (old & ~kPending) | kOwned | (old & kOwned ? kPending : 0) : old & ~(kPending | kOwned);
        while (!__atomic_compare_exchange_n(lock_word_, &old, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
        if (take && !(old & kOwned)) return;
        if (take) {
            sleep_us(10'000);
            continue;
        }
        if (!(old & kPending)) return;
        for (const Block& c : fadt_.pm1_control) { // tell the firmware that it can have it
            uint64_t v = 0;
            if (!c.len || !access(this, static_cast<Space>(c.space), c.addr, 2, false, &v)) continue;
            v |= kRelease;
            (void)access(this, static_cast<Space>(c.space), c.addr, 2, true, &v);
        }
        return;
    }
}

} // namespace acpi
