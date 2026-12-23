// vrtl: runs DOS .COM programs with the services of DOS and the BIOS they use most
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "machine.h"

#include "hw/x86_regs.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/time.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

namespace {

constexpr uint16_t kBiosSeg = 0xF000, kProgramSeg = 0x1000, kEnvSeg = 0x0800, kMemoryTop = 0xA000;
constexpr uint32_t kComStart = 0x100, kComMax = 0xFF00 - kComStart, kStubBytes = 4, kVectors = 256;
constexpr uint16_t kTrapPort = 0xE5; // each BIOS vector points to OUT kTrapPort, AL; IRET

struct Dos {
    Vm& vm;
    Console& console;
    abi::VmRegs g{};
    int exit_code = -1;
    bool done = false;
    uint16_t dta[2] = {kProgramSeg, 0x80};

    uint8_t al() const { return static_cast<uint8_t>(g.rax); }
    uint8_t ah() const { return static_cast<uint8_t>(g.rax >> 8); }
    static void set16(uint64_t& r, uint16_t v) { r = (r & ~0xFFFFull) | v; }
    static void set_low(uint64_t& r, uint8_t v) { r = (r & ~0xFFull) | v; }
    static uint32_t linear(uint16_t seg, uint64_t off) { return (static_cast<uint32_t>(seg) << 4) + static_cast<uint16_t>(off); }

    // The caller's flags lie on its stack behind the return address.
    void set_flag(uint64_t flag, bool on) {
        const uint32_t at = linear(g.ss.selector, g.rsp + 4u);
        const uint16_t f = vm.get<uint16_t>(at);
        vm.put(at, static_cast<uint16_t>(on ? f | flag : f & ~flag));
    }
    void result(uint16_t ax, bool error) {
        set16(g.rax, ax);
        set_flag(kEflagsCf, error);
    }

    static void out(const void* data, size_t n) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        for (ssize_t w = 0; n != 0 && (w = write(1, p, n)) > 0; n -= static_cast<size_t>(w)) p += w;
    }
    void put_char(uint8_t c) { out(&c, 1); }
    uint8_t get_char() {
        const int c = console.read(-1);
        if (c < 0) end(console.quit() ? 1 : 0);
        return c < 0 ? 0x1A : c == '\n' ? '\r' : static_cast<uint8_t>(c);
    }
    void end(int code) { exit_code = code, done = true; }

    void service(uint32_t vector);
    void int21();
    void read_line();
};

void Dos::read_line() {
    const uint32_t at = linear(g.ds.selector, g.rdx);
    const uint32_t max = vm.get<uint8_t>(at);
    uint32_t n = 0;
    while (!done) {
        const uint8_t c = get_char();
        if (c == '\r' || c == 0x1A) break;
        if (c == '\b' || c == 0x7F) {
            if (n != 0) --n, out("\b \b", 3);
        } else if (n + 1u < max) {
            vm.put(at + 2u + n++, c);
            put_char(c);
        }
    }
    vm.put(at + 1u, static_cast<uint8_t>(n));
    vm.put(at + 2u + n, static_cast<uint8_t>('\r'));
}

void Dos::int21() {
    const uint32_t ds_dx = linear(g.ds.selector, g.rdx);
    switch (ah()) {
    case 0x00: return end(0);
    case 0x01:
    case 0x08:
    case 0x07: {
        const uint8_t c = get_char();
        set_low(g.rax, c);
        if (ah() == 0x01) put_char(c);
        return;
    }
    case 0x02: return put_char(static_cast<uint8_t>(g.rdx));
    case 0x06: {
        if (static_cast<uint8_t>(g.rdx) != 0xFF) return put_char(static_cast<uint8_t>(g.rdx));
        const int c = console.read(0);
        set_low(g.rax, c < 0 ? 0 : static_cast<uint8_t>(c));
        return set_flag(kEflagsZf, c < 0);
    }
    case 0x09: {
        uint32_t n = 0;
        const uint8_t* text = vm.at(ds_dx, 1);
        while (text && vm.at(ds_dx, n + 1u) && n < 0x10000u && text[n] != '$') ++n;
        out(text, n);
        return set_low(g.rax, '$');
    }
    case 0x0A: return read_line();
    case 0x0B: return set_low(g.rax, 0); // no key waits
    case 0x19: return set_low(g.rax, 2); // drive C
    case 0x1A:
        dta[0] = g.ds.selector, dta[1] = static_cast<uint16_t>(g.rdx);
        return;
    case 0x25:
        vm.put(al() * 4u, static_cast<uint16_t>(g.rdx));
        vm.put(al() * 4u + 2u, g.ds.selector);
        return;
    case 0x2A:
    case 0x2C: {
        timespec now{};
        clock_gettime(CLOCK_REALTIME, &now);
        tm t{};
        localtime_r(&now.tv_sec, &t);
        if (ah() == 0x2A) {
            set16(g.rcx, static_cast<uint16_t>(t.tm_year + 1900));
            set16(g.rdx, static_cast<uint16_t>((t.tm_mon + 1) << 8 | t.tm_mday));
            return set_low(g.rax, static_cast<uint8_t>(t.tm_wday));
        }
        set16(g.rcx, static_cast<uint16_t>(t.tm_hour << 8 | t.tm_min));
        return set16(g.rdx, static_cast<uint16_t>(t.tm_sec << 8 | now.tv_nsec / 10'000'000));
    }
    case 0x2F:
        g.es = {dta[0], kSegData16, 0xFFFF, static_cast<uint64_t>(dta[0]) << 4};
        return set16(g.rbx, dta[1]);
    case 0x30:
        set16(g.rax, 0x0005); // DOS 5.0
        set16(g.rbx, 0);
        return set16(g.rcx, 0);
    case 0x35: {
        const uint16_t seg = vm.get<uint16_t>(al() * 4u + 2u);
        g.es = {seg, kSegData16, 0xFFFF, static_cast<uint64_t>(seg) << 4};
        return set16(g.rbx, vm.get<uint16_t>(al() * 4u));
    }
    case 0x40: {
        const uint16_t handle = static_cast<uint16_t>(g.rbx), n = static_cast<uint16_t>(g.rcx);
        const uint8_t* data = vm.at(ds_dx, n);
        if ((handle != 1 && handle != 2) || !data) return result(6, true); // invalid handle
        for (size_t done_bytes = 0; done_bytes < n;) {
            const ssize_t w = write(handle, data + done_bytes, n - done_bytes);
            if (w <= 0) return result(5, true); // access denied
            done_bytes += static_cast<size_t>(w);
        }
        return result(n, false);
    }
    case 0x4A: return set_flag(kEflagsCf, false); // it owns all memory already
    case 0x4C: return end(al());
    case 0x51:
    case 0x62: return set16(g.rbx, kProgramSeg);
    default:
        fprintf(stderr, "\r\nvrtl: DOS function %02Xh is not implemented\r\n", ah());
        return result(1, true); // invalid function
    }
}

void Dos::service(uint32_t vector) {
    switch (vector) {
    case 0x00:
    case 0x06:
        fprintf(stderr, "\r\nvrtl: %s at %04X:%04X\r\n", vector ? "invalid instruction" : "division error", vm.get<uint16_t>(linear(g.ss.selector, g.rsp + 2u)),
                vm.get<uint16_t>(linear(g.ss.selector, g.rsp)));
        return end(255);
    case 0x10:
        if (ah() == 0x0E) put_char(al());
        else if (ah() == 0x0F) set16(g.rax, 80u << 8 | 3u), set16(g.rbx, static_cast<uint16_t>(g.rbx & 0xFFu)); // text, 80 columns
        else if (ah() == 0x03) set16(g.rcx, 0x0607), set16(g.rdx, 0);
        return;
    case 0x11: return set16(g.rax, 0x0021);
    case 0x12: return set16(g.rax, kMemoryTop >> 6);
    case 0x16:
        if ((ah() & 0xEFu) == 0) return set16(g.rax, get_char());
        return set_flag(kEflagsZf, true); // no key waits
    case 0x1A: {
        const uint64_t seconds = static_cast<uint64_t>(time(nullptr)) % 86400u, ticks = seconds * 0x1800B0u / 86400u;
        set16(g.rcx, static_cast<uint16_t>(ticks >> 16));
        set16(g.rdx, static_cast<uint16_t>(ticks));
        return set_low(g.rax, 0);
    }
    case 0x20: return end(0);
    case 0x21: return int21();
    case 0x29: return put_char(al());
    default: return; // IRET
    }
}

} // namespace

int run_dos(Vm& vm, Console& console, const Image& program, int argc, char** argv) {
    if (program.size > kComMax) {
        fprintf(stderr, "vrtl: a .COM program has at most %u bytes\n", kComMax);
        return -1;
    }
    for (uint32_t v = 0; v < kVectors; ++v) {
        const uint8_t stub[kStubBytes] = {0xE6, kTrapPort, 0xCF, 0x90};
        const uint16_t to[2] = {static_cast<uint16_t>(v * kStubBytes), kBiosSeg};
        vm.put(v * 4u, to);
        vm.put(Dos::linear(kBiosSeg, v * kStubBytes), stub);
    }
    // Program segment prefix
    const uint32_t psp = Dos::linear(kProgramSeg, 0);
    vm.put(psp, static_cast<uint16_t>(0x20CD)); // INT 20h, where a RET of the program leads
    vm.put(psp + 2u, kMemoryTop);
    vm.put(psp + 0x2Cu, kEnvSeg);
    const uint8_t call_dos[3] = {0xCD, 0x21, 0xCB};
    vm.put(psp + 0x50u, call_dos);
    uint32_t n = 0;
    constexpr uint32_t kTailMax = 126;
    auto tail = [&](char c) { if (n < kTailMax) vm.put(psp + 0x81u + n++, static_cast<uint8_t>(c)); };
    for (int i = 0; i < argc; ++i) {
        tail(' ');
        for (const char* p = argv[i]; *p; ++p) tail(*p);
    }
    vm.put(psp + 0x80u, static_cast<uint8_t>(n));
    vm.put(psp + 0x81u + n, static_cast<uint8_t>('\r'));
    memcpy(vm.at(psp + kComStart, program.size), program.data, program.size);

    Dos dos{.vm = vm, .console = console};
    abi::VmRegs& g = dos.g;
    if (!vm.get_regs(g)) return -1;
    g.rax = g.rbx = g.rcx = g.rdx = g.rsi = g.rdi = g.rbp = 0;
    g.cs = {kProgramSeg, kSegCode16, 0xFFFF, static_cast<uint64_t>(kProgramSeg) << 4};
    g.ds = g.es = g.ss = {kProgramSeg, kSegData16, 0xFFFF, static_cast<uint64_t>(kProgramSeg) << 4};
    g.rip = kComStart;
    g.rsp = 0xFFFE; // the word there is 0
    g.rflags = kEflagsFixed | kEflagsIf;
    if (!vm.set_regs(g)) return -1;

    abi::VmRun r{};
    while (!dos.done) {
        r.limit_us = 100'000;
        if (!vm.run(r)) {
            fprintf(stderr, "vrtl: the kernel cannot run the VM\n");
            return -1;
        }
        r.flags = r.event = 0;
        const abi::VmExit& ex = r.exit;
        switch (ex.reason) {
        case abi::kVmExitIntr: {
            continue;
        }
        case abi::kVmExitInt: // VM86: the CPU leaves INT n to the VMM
            r.event = abi::kVmEventSoftInt | static_cast<uint32_t>(ex.mmio_gpa & 0xFFu);
            continue;
        case abi::kVmExitIo:
            if (ex.io_port != kTrapPort || ex.io_is_in) {
                if (ex.io_is_in) r.rax |= ex.io_size == 1 ? 0xFFu : 0xFFFFu, r.flags = abi::kVmRunGprs; // no devices
                continue;
            }
            if (!vm.get_regs(g)) return -1;
            if (g.cs.selector != kBiosSeg) continue;
            dos.service(static_cast<uint32_t>(g.rip & 0xFFFFu) / kStubBytes);
            if (!dos.done && !vm.set_regs(g)) return -1;
            continue;
        case abi::kVmExitHlt:
            if (r.rflags & kEflagsIf) usleep(1000);
            else dos.end(0);
            continue;
        default:
            fprintf(stderr, "\r\nvrtl: the program stopped at %04X:%04X (exit %u, code 0x%llx info 0x%llx)\r\n", (vm.get_regs(g), g.cs.selector), static_cast<unsigned>(r.rip & 0xFFFFu),
                    ex.reason, static_cast<unsigned long long>(ex.vendor_code), static_cast<unsigned long long>(ex.vendor_info1));
            return -1;
        }
    }
    return dos.exit_code;
}

} // namespace vrtl
