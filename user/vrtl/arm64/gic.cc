// vrtl: the interrupt controller of an AArch64 machine: distributor and CPU interfaces of a GICv2 (IHI 0048B)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gic.h"

#include "hw/arm_gic.h"

namespace vrtl {

using namespace hw::gic;

namespace {

constexpr uint32_t kWord = 32, kPerWord = 4, kConfigsPerWord = 16;

// The registers of an array that begins at first and has a bit, two bits or a byte for each of n interrupts
bool within(uint32_t reg, uint32_t first, uint32_t n, uint32_t per_word) { return reg >= first && reg - first < (n + per_word - 1) / per_word * 4; }

} // namespace

Gic::Gic(uint32_t cpus, uint32_t shared)
    : _cpus(cpus), _shared_from(kPrivate), _lines(cpus * kPrivate + (shared + kWord - 1) / kWord * kWord), _interfaces(cpus) {
    for (uint32_t cpu = 0; cpu < cpus; ++cpu)
        for (uint32_t id = 0; id < kSgis; ++id) line(cpu, id).edge = true;
}

// An edge is kept until it is acknowledged, a level counts as long as it is there (IHI 0048B, 1.4.2).
void Gic::set_level(uint32_t cpu, uint32_t id, bool on) {
    Line& l = line(cpu, id);
    if (on && !l.level && l.edge) l.latched = true;
    l.level = on;
}

uint32_t Gic::best(uint32_t cpu) const {
    uint32_t found = kSpurious, priority = kIdlePriority + 1;
    for (uint32_t id = 0; id < lines(); ++id) {
        const Line& l = line(cpu, id);
        if (!l.enabled || l.active || !l.pending() || (id >= _shared_from && !(l.targets >> cpu & 1u)) || l.priority >= priority) continue;
        found = id, priority = l.priority;
    }
    return found;
}

// Below the priority mask, and of a higher group priority than what the CPU handles (IHI 0048B, 3.3)
bool Gic::preempts(const Cpu& c, uint32_t priority) const {
    const uint32_t group = ~((2u << c.binary_point) - 1u);
    const uint32_t running = c.active_priorities ? static_cast<uint32_t>(__builtin_ctz(c.active_priorities)) << kPriorityShift : kIdlePriority;
    return priority < c.mask && (!c.active_priorities || (priority & group) < (running & group));
}

bool Gic::output(uint32_t cpu) const {
    const Cpu& c = _interfaces[cpu];
    if (!(_control & kDCtlrEnable) || !(c.control & kCCtlrEnable)) return false;
    const uint32_t id = best(cpu);
    return id != kSpurious && preempts(c, line(cpu, id).priority);
}

uint32_t Gic::acknowledge(uint32_t cpu) {
    if (!output(cpu)) return kSpurious;
    const uint32_t id = best(cpu);
    Line& l = line(cpu, id);
    uint32_t source = 0;
    if (l.sources) {
        source = static_cast<uint32_t>(__builtin_ctz(l.sources));
        l.sources = static_cast<uint8_t>(l.sources & (l.sources - 1u));
    }
    l.latched = false, l.active = true;
    _interfaces[cpu].active_priorities |= 1u << (l.priority >> kPriorityShift);
    return id | source << kCIarCpuShift;
}

void Gic::cpu_interface(uint32_t cpu, uint32_t at, bool in, uint32_t& v) {
    Cpu& c = _interfaces[cpu];
    const uint32_t id = v & kCIarId;
    if (in) v = 0;
    switch (at) {
    case kCCtlr:
        if (in) v = c.control;
        else c.control = v & (kCCtlrEnable | kCCtlrEoiMode);
        break;
    case kCPmr:
        if (in) v = c.mask;
        else c.mask = v & kPriorityMask;
        break;
    case kCBpr:
        if (in) v = c.binary_point;
        else c.binary_point = (v & kMaxBinaryPoint) < kMinBinaryPoint ? kMinBinaryPoint : v & kMaxBinaryPoint;
        break;
    case kCIar:
        if (in) v = acknowledge(cpu);
        break;
    case kCEoir: // the priority drops; the interrupt is done as well unless GICC_DIR is to say so
        if (in || id >= lines()) break;
        c.active_priorities &= c.active_priorities - 1u;
        if (!(c.control & kCCtlrEoiMode)) line(cpu, id).active = false;
        break;
    case kCDir:
        if (!in && id < lines() && (c.control & kCCtlrEoiMode)) line(cpu, id).active = false;
        break;
    case kCRpr:
        if (in) v = c.active_priorities ? static_cast<uint32_t>(__builtin_ctz(c.active_priorities)) << kPriorityShift : kIdlePriority;
        break;
    case kCHppir:
        if (in) {
            v = best(cpu);
            if (v != kSpurious && line(cpu, v).sources) v |= static_cast<uint32_t>(__builtin_ctz(line(cpu, v).sources)) << kCIarCpuShift;
        }
        break;
    case kCApr:
        if (in) v = c.active_priorities;
        else c.active_priorities = v;
        break;
    case kCIidr:
        if (in) v = kCIidrVersion2;
        break;
    default:
        break;
    }
}

template <class F> uint32_t Gic::bits(uint32_t cpu, uint32_t first, F f) const {
    uint32_t v = 0;
    for (uint32_t i = 0; i < kWord && first + i < lines(); ++i) v |= static_cast<uint32_t>(f(line(cpu, first + i))) << i;
    return v;
}

template <class F> void Gic::each(uint32_t cpu, uint32_t first, uint32_t set, F f) {
    for (; set; set &= set - 1u) {
        const uint32_t id = first + static_cast<uint32_t>(__builtin_ctz(set));
        if (id < lines()) f(line(cpu, id), id);
    }
}

uint32_t Gic::read(uint32_t cpu, uint32_t reg) const {
    const uint32_t n = lines();
    uint32_t v = 0;
    if (reg == kDCtlr) return _control;
    if (reg == kDTyper) return (n / kWord - 1u) | (_cpus - 1u) << kDTyperCpusShift;
    if (reg == kDPidr2) return kDPidr2Version2;
    if (within(reg, kDIsenabler, n, kWord)) return bits(cpu, (reg - kDIsenabler) * 8u, [](const Line& l) { return l.enabled; });
    if (within(reg, kDIcenabler, n, kWord)) return bits(cpu, (reg - kDIcenabler) * 8u, [](const Line& l) { return l.enabled; });
    if (within(reg, kDIspendr, n, kWord)) return bits(cpu, (reg - kDIspendr) * 8u, [](const Line& l) { return l.pending(); });
    if (within(reg, kDIcpendr, n, kWord)) return bits(cpu, (reg - kDIcpendr) * 8u, [](const Line& l) { return l.pending(); });
    if (within(reg, kDIsactiver, n, kWord)) return bits(cpu, (reg - kDIsactiver) * 8u, [](const Line& l) { return l.active; });
    if (within(reg, kDIcactiver, n, kWord)) return bits(cpu, (reg - kDIcactiver) * 8u, [](const Line& l) { return l.active; });
    if (within(reg, kDIcfgr, n, kConfigsPerWord)) {
        const uint32_t first = (reg - kDIcfgr) * 4u;
        for (uint32_t i = 0; i < kConfigsPerWord && first + i < n; ++i) v |= (line(cpu, first + i).edge ? kDIcfgrEdge : 0u) << i * 2u;
        return v;
    }
    const bool priority = within(reg, kDIpriorityr, n, kPerWord), targets = within(reg, kDItargetsr, n, kPerWord);
    const bool sgis = within(reg, kDCpendsgir, kSgis, kPerWord) || within(reg, kDSpendsgir, kSgis, kPerWord);
    if (!priority && !targets && !sgis) return 0;
    const uint32_t first = reg - (priority ? kDIpriorityr : targets ? kDItargetsr : reg < kDSpendsgir ? kDCpendsgir : kDSpendsgir);
    for (uint32_t i = 0; i < kPerWord && first + i < n; ++i) {
        const Line& l = line(cpu, first + i);
        const uint32_t byte = priority ? l.priority : sgis ? l.sources : first + i < _shared_from ? 1u << cpu : l.targets;
        v |= byte << i * 8u;
    }
    return v;
}

void Gic::write(uint32_t cpu, uint32_t reg, uint32_t v, uint32_t written) {
    const uint32_t n = lines(), all = (1u << _cpus) - 1u;
    if (reg == kDCtlr) {
        _control = v & written & kDCtlrEnable;
    } else if (within(reg, kDIsenabler, n, kWord)) {
        each(cpu, (reg - kDIsenabler) * 8u, v, [](Line& l, uint32_t) { l.enabled = true; });
    } else if (within(reg, kDIcenabler, n, kWord)) {
        each(cpu, (reg - kDIcenabler) * 8u, v, [](Line& l, uint32_t) { l.enabled = false; });
    } else if (within(reg, kDIspendr, n, kWord)) { // those of SGIs are GICD_SPENDSGIR
        each(cpu, (reg - kDIspendr) * 8u, v, [](Line& l, uint32_t id) { l.latched = l.latched || id >= kSgis; });
    } else if (within(reg, kDIcpendr, n, kWord)) {
        each(cpu, (reg - kDIcpendr) * 8u, v, [](Line& l, uint32_t) { l.latched = false; });
    } else if (within(reg, kDIsactiver, n, kWord)) {
        each(cpu, (reg - kDIsactiver) * 8u, v, [](Line& l, uint32_t) { l.active = true; });
    } else if (within(reg, kDIcactiver, n, kWord)) {
        each(cpu, (reg - kDIcactiver) * 8u, v, [](Line& l, uint32_t) { l.active = false; });
    } else if (within(reg, kDIcfgr, n, kConfigsPerWord)) { // SGIs stay edges
        const uint32_t first = (reg - kDIcfgr) * 4u;
        for (uint32_t i = 0; i < kConfigsPerWord && first + i < n; ++i)
            if (first + i >= kSgis && (written >> i * 2u & kDIcfgrEdge)) line(cpu, first + i).edge = v >> i * 2u & kDIcfgrEdge;
    } else if (reg == kDSgir) {
        const uint32_t filter = v >> kDSgirFilterShift & kDSgirFilter;
        const uint32_t to = filter == kDSgirToList ? v >> kDSgirTargetsShift & kDSgirTargets : filter == kDSgirToOthers ? ~(1u << cpu) : filter == kDSgirToSelf ? 1u << cpu : 0;
        for (uint32_t left = to & all; left; left &= left - 1u) line(static_cast<uint32_t>(__builtin_ctz(left)), v & kDSgirId).sources |= static_cast<uint8_t>(1u << cpu);
    } else {
        const bool priority = within(reg, kDIpriorityr, n, kPerWord), targets = within(reg, kDItargetsr, n, kPerWord);
        const bool clear = within(reg, kDCpendsgir, kSgis, kPerWord), set = within(reg, kDSpendsgir, kSgis, kPerWord);
        if (!priority && !targets && !clear && !set) return;
        const uint32_t first = reg - (priority ? kDIpriorityr : targets ? kDItargetsr : clear ? kDCpendsgir : kDSpendsgir);
        for (uint32_t i = 0; i < kPerWord && first + i < n; ++i) {
            if (!(written >> i * 8u & 0xFFu)) continue;
            Line& l = line(cpu, first + i);
            const uint32_t byte = v >> i * 8u & 0xFFu;
            if (priority) l.priority = static_cast<uint8_t>(byte & kPriorityMask);
            else if (targets && first + i >= _shared_from) l.targets = static_cast<uint8_t>(byte & all);
            else if (clear) l.sources = static_cast<uint8_t>(l.sources & ~byte);
            else if (set) l.sources = static_cast<uint8_t>(l.sources | (byte & all));
        }
    }
}

// Registers are words; those with a byte for each interrupt are also read and written by the byte (IHI 0048B, 4.1.4).
void Gic::distributor(uint32_t cpu, uint32_t at, bool in, uint32_t bytes, uint32_t& v) {
    const uint32_t shift = (at & 3u) * 8u, part = bytes >= 4 ? ~0u : (1u << bytes * 8u) - 1u;
    if (in) v = read(cpu, at & ~3u) >> shift & part;
    else write(cpu, at & ~3u, (v & part) << shift, part << shift);
}

} // namespace vrtl
