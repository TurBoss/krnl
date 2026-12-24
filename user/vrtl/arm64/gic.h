// vrtl: the interrupt controller of an AArch64 machine, a GICv2 without the Security Extensions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>
#include <vector>

namespace vrtl {

// All interrupts are of group 0 and reach the CPU as its IRQ. The caller serializes the calls.
class Gic {
public:
    Gic(uint32_t cpus, uint32_t shared); // shared: interrupts of all CPUs, in whole registers of 32
    uint32_t lines() const { return _shared_from + static_cast<uint32_t>(_lines.size()) - _shared_from * _cpus; }

    void set_level(uint32_t cpu, uint32_t id, bool on); // the input of an interrupt; of a private one that of the CPU
    void distributor(uint32_t cpu, uint32_t at, bool in, uint32_t bytes, uint32_t& v);
    void cpu_interface(uint32_t cpu, uint32_t at, bool in, uint32_t& v); // a register of 32 bits
    bool output(uint32_t cpu) const;                                     // the IRQ of the CPU

private:
    static constexpr uint32_t kPriorityBits = 5, kPriorityShift = 8 - kPriorityBits;
    static constexpr uint32_t kPriorityMask = 0xFFu << kPriorityShift & 0xFF, kMinBinaryPoint = kPriorityShift - 1, kMaxBinaryPoint = 7;

    struct Line {
        uint8_t priority = 0, targets = 0;
        uint8_t sources = 0; // of an SGI: the CPUs that sent it
        bool enabled = false, level = false, latched = false, active = false, edge = false;
        bool pending() const { return latched || sources || (level && !edge); }
    };
    struct Cpu {
        uint32_t control = 0, mask = 0, binary_point = kMinBinaryPoint;
        uint32_t active_priorities = 0; // a bit for each priority that an acknowledged interrupt has
    };

    Line& line(uint32_t cpu, uint32_t id) { return _lines[id < _shared_from ? cpu * _shared_from + id : _cpus * _shared_from + id - _shared_from]; }
    const Line& line(uint32_t cpu, uint32_t id) const { return const_cast<Gic*>(this)->line(cpu, id); }
    uint32_t best(uint32_t cpu) const; // the pending interrupt of the highest priority, or kSpurious
    bool preempts(const Cpu& c, uint32_t priority) const;
    uint32_t acknowledge(uint32_t cpu);
    uint32_t read(uint32_t cpu, uint32_t reg) const;
    void write(uint32_t cpu, uint32_t reg, uint32_t v, uint32_t written); // written: the bits of v that the access has
    template <class F> uint32_t bits(uint32_t cpu, uint32_t first, F f) const;
    template <class F> void each(uint32_t cpu, uint32_t first, uint32_t set, F f);

    uint32_t _cpus, _shared_from;
    uint32_t _control = 0;
    std::vector<Line> _lines; // the private ones of each CPU, then the shared ones
    std::vector<Cpu> _interfaces;
};

} // namespace vrtl
