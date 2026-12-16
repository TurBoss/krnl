// Collaborative processor performance control through the registers that _CPC describes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "power/cpu/cpc.h"

namespace power {

using F = CpcField;

bool Cpc::parse(acpi::Reader r) {
    acpi::Reader::Item all, i;
    uint64_t count = 0, revision = 0;
    if (!r.next(all) || all.type != abi::kAcpiPackage || !r.next_int(count) || !r.next_int(revision) || revision < 2) return false;
    if (count > all.len) return false;
    for (CpcValue& x : v) x = {};
    for (uint32_t at = 0; at + 2 < count; ++at) {
        if (!r.next(i) || !r.skip(i)) return false;
        if (at >= static_cast<uint32_t>(F::kCount)) continue; // later revisions add entries
        CpcValue& x = v[at];
        if (i.type == abi::kAcpiInt) x.num = i.num, x.given = true;
        else if (i.type == abi::kAcpiBuffer) x.given = parse_register(i, x.reg) && x.reg.present();
    }
    return (*this)[F::kHighest].given && (*this)[F::kNominal].given && (*this)[F::kLowest].given;
}

bool Cpc::get(Registers& regs, F f, uint32_t& out) const {
    const CpcValue& x = (*this)[f];
    uint64_t n = x.num;
    if (!x.given || (x.reg.present() && !regs.read(cpu, x.reg, n)) || n > ~0u) return false;
    return out = static_cast<uint32_t>(n), true;
}

bool Cpc::put(Registers& regs, F f, uint64_t x) const {
    const CpcValue& to = (*this)[f];
    return to.reg.present() && regs.write(cpu, to.reg, x);
}

bool Cpc::read_range(Registers& regs) {
    if (!get(regs, F::kHighest, highest) || !get(regs, F::kNominal, nominal) || !get(regs, F::kLowest, lowest)) return false;
    if (!lowest || lowest > nominal || nominal > highest) return false;
    if (!get(regs, F::kLowestNonlinear, efficient) || efficient < lowest || efficient > nominal) efficient = lowest;
    return true;
}

size_t start_cpc(Registers& regs, Cpc* cpus, size_t count, uint8_t preference) {
    size_t running = 0;
    const auto each = [&](const auto& fn) { for (size_t i = 0; i < count; ++i) if (cpus[i].running) fn(cpus[i]); };
    for (size_t i = 0; i < count; ++i) cpus[i].running = true;
    regs.refresh();
    each([&](Cpc& c) { c.running = c.read_range(regs); });
    each([&](Cpc& c) { if (c[F::kEnable].reg.present()) c.running = c.put(regs, F::kEnable, 1); });
    if (!regs.commit()) return 0;
    each([&](Cpc& c) { if (c[F::kAutonomous].reg.present()) (void)c.put(regs, F::kAutonomous, 1); });
    (void)regs.commit();
    // A platform that does not take the selection must not be left alone with the speed, so it is read back.
    regs.refresh();
    each([&](Cpc& c) {
        uint32_t on = 0;
        c.autonomous = c.get(regs, F::kAutonomous, on) && (on & 1);
        (void)c.put(regs, F::kMinimum, c.efficient);
        (void)c.put(regs, F::kMaximum, c.highest);
        const bool asked = c.put(regs, F::kDesired, c.autonomous ? 0 : c.highest); // 0 is no hint
        if (c.autonomous) (void)c.put(regs, F::kEnergyPreference, preference);
        else c.running = asked;
    });
    if (!regs.commit()) return 0;
    each([&](Cpc&) { ++running; });
    return running;
}

} // namespace power
