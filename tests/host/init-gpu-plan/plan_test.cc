// init's choice of card 0 and the devices with a gpu-srv instance of their own (user/init/gpu_plan.h)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <vector>
#include "init/gpu_plan.h"

namespace {

using init::GpuCand;
using init::GpuPlan;
constexpr size_t kNone = GpuPlan::kNone;
const GpuCand kVga{true, false, false}, kRouted{true, true, false}, kVoodoo{false, false, true}, k3d{false, false, false};
int g_checks = 0, g_failed = 0;

// devs in /dev/pci order; card0 and the devices with an instance of their own as expected
void expect(const char* what, const std::vector<GpuCand>& devs, bool split, size_t card0, const std::vector<size_t>& own) {
    const GpuPlan p = init::plan_gpu_cards(devs.data(), devs.size());
    std::vector<size_t> got;
    for (size_t i = 0; i < devs.size(); ++i)
        if (p.own_instance(i)) got.push_back(i);
    bool addon0 = p.card0 != kNone && p.card0 < devs.size() && devs[p.card0].addon;
    ++g_checks;
    if (p.split != split || p.card0 != card0 || got != own || addon0) {
        ++g_failed;
        std::printf("FAIL %s: split %d card0 %zd, %zu own instances%s\n", what, p.split, p.card0 == kNone ? ssize_t{-1} : static_cast<ssize_t>(p.card0),
                    got.size(), addon0 ? ", an add-on as card 0" : "");
    }
}

} // namespace

int main() {
    expect("no device", {}, false, kNone, {});
    expect("one VGA card", {kRouted}, false, kNone, {});
    expect("one VGA card, not routed", {kVga}, false, kNone, {});
    expect("a Voodoo in a lower slot than the routed VGA card", {kVoodoo, kRouted}, true, 1, {0});
    expect("a Voodoo in a lower slot, no routed VGA", {kVoodoo, kVga}, true, 1, {0});
    expect("a Voodoo2 SLI pair below the VGA card", {kVoodoo, kVoodoo, kVga}, true, 2, {0, 1});
    expect("no routed VGA: the first VGA-class card", {k3d, kVga, kVga}, true, 1, {0, 2});
    expect("no VGA class: the first device that is not an add-on", {kVoodoo, k3d, k3d}, true, 1, {0, 2});
    expect("a Voodoo-only machine: card 0 keeps its default arguments", {kVoodoo}, true, kNone, {0});
    expect("two Voodoos and nothing else", {kVoodoo, kVoodoo}, true, kNone, {0, 1});
    expect("two VGA cards, the second routed", {kVga, kRouted}, true, 1, {0});
    expect("two VGA cards, the first routed", {kRouted, kVga}, true, 0, {1});
    expect("two routed VGA cards: the first", {kRouted, kRouted}, true, 0, {1});
    expect("VGA card, Voodoo, 3D controller", {kRouted, kVoodoo, k3d}, true, 0, {1, 2});
    std::printf("%s: %d of %d checks failed\n", g_failed ? "FAIL" : "PASS", g_failed, g_checks);
    return g_failed != 0;
}
