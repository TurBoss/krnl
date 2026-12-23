// Host test: vrtl's JIT against its interpreter, on random programs of 16 and 32 bits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// jit_test [programs [seed]]: both have to end each program with the same registers and memory.

#include "hw/x86_regs.h"
#include "vrtl/machine.h"

#include <random>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

using namespace vrtl;

namespace vrtl {

// A VM without a kernel: its CPU never runs.
static abi::VmRegs g_regs;
Vm::~Vm() { free(_ram); }
bool Vm::create(uint64_t bytes, bool) {
    _ram = static_cast<uint8_t*>(calloc(1, bytes));
    _ram_size = bytes;
    return _ram;
}
bool Vm::map(uint64_t, uint64_t, bool) { return true; }
int32_t Vm::call(abi::IoRing&, abi::VmOp op, void* arg, uint32_t) {
    op == abi::kVmGetRegs ? memcpy(arg, &g_regs, sizeof(g_regs)) : memcpy(&g_regs, arg, sizeof(g_regs));
    return 0;
}
bool Vm::add_vcpu() { return false; }
void Vm::kick(uint32_t) {}

} // namespace vrtl

namespace {

constexpr uint32_t kRam = 0x100000, kCode = 0x1000, kData = 0x40000, kStack = 0x90000;
constexpr uint32_t kRealSeg = 0x1000; // of data and stack in real mode

struct Program {
    std::vector<uint8_t> code{};
    abi::VmRegs regs{};
    std::vector<uint8_t> data{};
};

class Generator {
public:
    explicit Generator(uint32_t seed) : _random(seed) {}

    Program make(uint32_t kind) {
        _p = Program{};
        _wide = kind != 2;
        set_registers(kind);
        const uint32_t loops = below(3) + 1u;
        for (uint32_t i = 0; i < loops; ++i) loop();
        emit({0xF4}); // HLT is the CPU's
        _p.data.resize(kRam - kData);
        for (uint8_t& b : _p.data) b = static_cast<uint8_t>(_random());
        return _p;
    }

private:
    uint32_t below(uint32_t n) { return static_cast<uint32_t>(_random()) % n; }
    void emit(std::initializer_list<uint32_t> bytes) {
        for (const uint32_t b : bytes) _p.code.push_back(static_cast<uint8_t>(b));
    }
    void number(uint32_t v, uint32_t bytes) {
        for (uint32_t i = 0; i < bytes; ++i) emit({v >> i * 8u});
    }
    uint32_t interesting() {
        constexpr uint32_t kValues[] = {0, 1, 2, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
        return below(2) ? kValues[below(12)] : static_cast<uint32_t>(_random());
    }

    void set_registers(uint32_t kind) {
        abi::VmRegs& g = _p.regs;
        uint64_t* const r[] = {&g.rax, &g.rbx, &g.rdx, &g.rsi, &g.rdi, &g.rbp};
        for (uint64_t* v : r) *v = interesting();
        g.rflags = 0x202;
        const uint32_t limit = kind == 0 ? 0xFFFFFFFFu : kind == 1 ? kRam - kData - 1u : 0xFFFFu;
        const uint32_t base = kind == 0 ? 0 : kind == 1 ? kData : kRealSeg * 16u;
        const uint16_t big = _wide ? hw::kSegDefault32 : 0;
        const abi::VmSeg data{static_cast<uint16_t>(kRealSeg), static_cast<uint16_t>(0x93u | big), limit, base};
        g.ds = g.es = g.ss = g.fs = g.gs = data;
        g.cs = {0, static_cast<uint16_t>(0x9Bu | big), _wide ? 0xFFFFFFFFu : 0xFFFFu, 0};
        if (kind == 1) g.gs.attrib = static_cast<uint16_t>(0x91u | big); // read only
        g.cr0 = _wide ? 0x11 : 0x10;
        g.rip = kCode;
        g.rsp = kind == 0 ? kStack : 0x8000;
    }

    bool counter(uint32_t reg, bool byte) const { return (reg & (byte ? 3u : 7u)) == 1; }

    // ModRM with its displacement; registers that the loops need are not written.
    void modrm(uint32_t reg, bool byte) {
        const uint32_t mode = below(3) ? 3 : below(3);
        uint32_t rm = below(8);
        if (mode == 3) {
            while (counter(rm, byte) || (!byte && rm == 4)) rm = below(8);
            return emit({0xC0u | reg << 3 | rm});
        }
        emit({mode << 6 | reg << 3 | rm});
        if (_wide) {
            uint32_t base = rm;
            if (rm == 4) base = below(8), emit({below(4) << 6 | below(8) << 3 | base});
            if (mode == 0 && base == 5) number(_p.regs.ds.base ? below(0x8000) : kData + below(0x8000), 4);
        } else if (mode == 0 && rm == 6) {
            number(static_cast<uint32_t>(_random()), 2);
        }
        if (mode == 1) emit({static_cast<uint32_t>(_random())});
        if (mode == 2) number(below(4) ? below(0x1000) : static_cast<uint32_t>(_random()), _wide ? 4 : 2);
    }

    // Makes an address of a register that points to data
    void point() {
        constexpr uint32_t kPointers[] = {3, 5, 6, 7};
        const uint32_t r = kPointers[below(4)];
        emit({0x81, 0xE0u | r});
        number(0x3FFF, _wide ? 4 : 2);
        if (!_wide || _p.regs.ds.base) return;
        emit({0x81, 0xC8u | r});
        number(kData, 4);
    }

    void instruction() {
        uint32_t reg = below(8);
        const bool byte = below(3) == 0;
        const bool narrow = !byte && below(4) == 0;
        const uint32_t w = byte ? 0 : 1, size = byte ? 1 : _wide != narrow ? 4 : 2;
        while (counter(reg, byte) || (!byte && reg == 4)) reg = below(8);
        const uint32_t kind = below(26);
        if (kind == 0 || kind == 1) return point();
        if (narrow) emit({0x66});
        if (below(16) == 0) emit({below(2) ? 0x26u : 0x65u});
        switch (kind) {
        case 2: case 3: case 4: case 5: emit({below(8) << 3 | below(2) << 1 | w}), modrm(reg, byte); break;
        case 6: emit({below(8) << 3 | 4u | w}), number(interesting(), size); break;
        case 7: case 8: emit({0x80u | w}), modrm(below(8), byte), number(interesting(), size); break;
        case 9: emit({0x83}), modrm(below(8), false), emit({interesting()}); break;
        case 10: case 11: emit({0x88u | below(2) << 1 | w}), modrm(reg, byte); break;
        case 12: emit({0xC0u | w}), modrm(below(8), byte), emit({below(33)}); break;
        case 13: emit({0xD0u | w | below(2) << 1}), modrm(below(8), byte); break;
        case 14: emit({(below(2) ? 0x40u : 0x48u) | (reg == 1 || reg == 4 ? 0 : reg)}); break;
        case 15: emit({0xF6u | w}); {
            const uint32_t which = below(8);
            modrm(which, byte);
            if (which < 2) number(interesting(), size);
            break;
        }
        case 16: emit({0x0F, (below(2) ? 0xB6u : 0xBEu) | below(2)}), modrm(byte && (reg == 1 || reg == 4) ? 0 : reg, true); break;
        case 17: emit({0x0F, 0x90u | below(16)}), modrm(0, true); break;
        case 18: emit({0x0F, 0x40u | below(16)}), modrm(byte && (reg == 1 || reg == 4) ? 2 : reg, false); break;
        case 19: emit({0x0F, 0xAF}), modrm(byte && (reg == 1 || reg == 4) ? 2 : reg, false); break;
        case 20: emit({below(2) ? 0x69u : 0x6Bu}); {
            const uint32_t op = _p.code.back();
            modrm(byte && (reg == 1 || reg == 4) ? 2 : reg, false);
            number(interesting(), op == 0x6B ? 1 : byte ? (_wide ? 4 : 2) : size);
            break;
        }
        case 21: emit({0x0F, below(2) ? 0xA4u : 0xACu}), modrm(byte && (reg == 1 || reg == 4) ? 2 : reg, false), emit({below(17)}); break;
        case 22: emit({0x8D, 0x40u | (byte && (reg == 1 || reg == 4) ? 0 : reg) << 3 | (reg == 4 ? 0 : reg), interesting()}); break;
        case 23: emit({0x98u | below(2)}); break;
        case 24: emit({0x50u | (reg == 4 && byte ? 0 : reg)}), emit({0x58u | (byte && (reg == 1 || reg == 4) ? 0 : reg)}); break;
        default: emit({byte ? 0xA8u : 0xA9u}), number(interesting(), size); break;
        }
    }

    void loop() {
        emit({0xB9u}); // CX
        number(below(30) + 10u, _wide ? 4 : 2);
        const size_t start = _p.code.size();
        const uint32_t n = below(12) + 1u;
        for (uint32_t i = 0; i < n; ++i) {
            if (below(5)) {
                instruction();
                continue;
            }
            emit({0x70u | below(16), 0});
            const size_t from = _p.code.size();
            for (uint32_t k = below(3) + 1u; k; --k) instruction();
            _p.code[from - 1u] = static_cast<uint8_t>(_p.code.size() - from);
        }
        const size_t back = _p.code.size() - start;
        if (back < 100 && below(3) == 0) return emit({0xE2u, 0u - static_cast<uint32_t>(back) - 2u});
        emit({0x49, 0x0F, 0x85});
        number(0u - static_cast<uint32_t>(back) - (_wide ? 7u : 5u), _wide ? 4 : 2);
    }

    std::mt19937 _random;
    Program _p{};
    bool _wide = true;
};

struct Result {
    abi::VmRegs regs{};
    std::vector<uint8_t> ram{};
    bool ended = false;
    Jit::Counts jit{};
};

struct Bench {
    Vm vm{};
    Console console{};
    PciBus pci{};
    Machine machine{vm, console, pci};
    Bench() { vm.create(kRam); }

    Result run(const Program& p, uint32_t hot) {
        uint8_t* const ram = vm.at(0, kRam);
        memset(ram, 0, kRam);
        memcpy(ram + kCode, p.code.data(), p.code.size());
        memcpy(ram + kData, p.data.data(), p.data.size());
        g_regs = p.regs;
        Interpreter interpreter(machine, machine.cpu(0), hot);
        Result r;
        constexpr uint32_t kRuns = 1024; // of some thousand instructions: the time is over at once
        for (uint32_t i = 0; i < kRuns && !r.ended; ++i) r.ended = !interpreter.run(0);
        r.regs = g_regs;
        r.jit = interpreter.jit().counts();
        r.ram.assign(ram, ram + kRam);
        return r;
    }
};

bool same(const Program& p, const Result& a, const Result& b) {
    if (!memcmp(&a.regs, &b.regs, sizeof(a.regs)) && a.ram == b.ram) return true;
    const uint64_t *const x = &a.regs.rax, *const y = &b.regs.rax;
    constexpr const char* kNames[] = {"ax", "bx", "cx", "dx", "si", "di", "bp", "sp", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "ip", "flags"};
    for (uint32_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); ++i)
        if (x[i] != y[i]) printf("  %s: interpreter %llx, JIT %llx\n", kNames[i], static_cast<unsigned long long>(x[i]), static_cast<unsigned long long>(y[i]));
    for (uint32_t i = 0, shown = 0; i < kRam && shown < 4; ++i)
        if (a.ram[i] != b.ram[i]) printf("  [%x]: interpreter %02x, JIT %02x\n", i, a.ram[i], b.ram[i]), ++shown;
    printf("  code:");
    for (const uint8_t c : p.code) printf(" %02x", c);
    printf("\n");
    return false;
}

// Code that changes the immediate and the displacement of a loop before each use, as games do
Program patching() {
    Program p = Generator(1).make(0);
    p.code = {0xBE, 200, 0, 0, 0,                         // mov esi, 200
              0x89, 0x35, 0x1D, 0x10, 0, 0,               // outer: mov [imm], esi
              0x81, 0x05, 0x23, 0x10, 0, 0, 4, 0, 0, 0,   // add dword [disp], 4
              0xB9, 60, 0, 0, 0,                          // mov ecx, 60
              0x90,                                       // nop
              0x81, 0xC3, 0, 0, 0, 0,                     // inner: add ebx, imm
              0x01, 0x1D, 0, 0, 5, 0,                     // add [disp], ebx
              0x49, 0x75, 0xF1,                           // dec ecx; jnz inner
              0x4E, 0x75, 0xD8,                           // dec esi; jnz outer
              0xF4};
    return p;
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t programs = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300, seed = argc > 2 ? static_cast<uint32_t>(atoi(argv[2])) : 1;
    Bench bench;
    uint32_t failed = 0, endless = 0, translated = 0, refused = 0;
    uint64_t entered = 0;
    {
        const Program p = patching();
        const Result a = bench.run(p, 0), b = bench.run(p, 16);
        if (!a.ended || !b.ended || !same(p, a, b)) printf("patched code: FAILED\n"), ++failed;
    }
    for (uint32_t i = 0; i < programs; ++i) {
        const Program p = Generator(seed + i).make(i % 3u);
        const Result a = bench.run(p, 0), b = bench.run(p, 4);
        translated += b.jit.translated, refused += b.jit.failed, entered += b.jit.entered;
        if (!a.ended || !b.ended) ++endless;
        else if (!same(p, a, b)) {
            printf("program %u (%s): FAILED\n", seed + i, i % 3u == 0 ? "flat" : i % 3u == 1 ? "segments" : "16 bits");
            if (++failed == 5) break;
        }
    }
    printf("vrtl JIT: %u programs, %u without an end, %u failed; %u regions translated, %u refused, entered %llu times\n", programs, endless, failed, translated, refused, static_cast<unsigned long long>(entered));
    return failed || refused || !translated ? 1 : 0;
}
