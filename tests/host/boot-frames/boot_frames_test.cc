// Frames of packed boot modules (hal/common/boot_frames.h): aliases and the pages given away after unpacking
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <map>
#include <vector>

#include "hal/common/boot_frames.h"

namespace {

int g_checks = 0, g_fails = 0;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) ++g_fails, std::printf("FAIL: %s\n", what);
}

// The release loop of hal/x86_64/efi/hal.cc: every page that goes to the allocator, counted.
std::map<uint64_t, int> released(const std::vector<hal::BootModule>& mods) {
    std::map<uint64_t, int> pages;
    for (uint32_t i = 0; i < mods.size(); ++i) {
        if (hal::frame_entry(mods.data(), i) != i) continue;
        const auto at = reinterpret_cast<uint64_t>(mods[i].data);
        const hal::PageSpan s = hal::pages_inside(at, at + mods[i].size);
        for (uint64_t p = s.base; p < s.end; p += 4096) ++pages[p];
    }
    return pages;
}

} // namespace

int main() {
    alignas(4096) static uint8_t image[64 * 4096];
    const std::vector<hal::BootModule> mods = {
        {"init", image + 16, 3 * 4096},
        {"login", image + 5 * 4096 + 100, 20 * 4096}, // large, named three times
        {"su", image + 5 * 4096 + 100, 20 * 4096},
        {"passwd", image + 5 * 4096 + 100, 20 * 4096},
        {"tiny", image + 30 * 4096 + 8, 4000},
        {"poweroff", image + 32 * 4096, 8 * 4096},
        {"halt", image + 32 * 4096, 8 * 4096},
    };
    check(hal::frame_entry(mods.data(), 0) == 0, "first entry is its own frame");
    check(hal::frame_entry(mods.data(), 2) == 1 && hal::frame_entry(mods.data(), 3) == 1, "su and passwd share login's frame");
    check(hal::frame_entry(mods.data(), 6) == 5, "halt shares poweroff's frame");

    const auto pages = released(mods);
    bool once = true;
    for (const auto& [page, n] : pages) once = once && n == 1;
    check(once, "each page is given away once");
    const auto base = reinterpret_cast<uint64_t>(image);
    check(pages.size() == 2 + 19 + 0 + 8, "whole pages inside each frame only");
    check(!pages.count(base) && pages.count(base + 4096) && !pages.count(base + 3 * 4096), "unaligned start and end are kept");
    check(!pages.count(base + 30 * 4096), "a frame below a page gives none");
    check(pages.count(base + 32 * 4096) && pages.count(base + 39 * 4096) && !pages.count(base + 40 * 4096), "aligned frame entirely");

    const hal::PageSpan top = hal::pages_inside(~uint64_t{0} - 100, ~uint64_t{0});
    check(top.base == top.end, "no wrap at the end of the address space");
    std::printf("%s: %d checks, %d failed\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    return g_fails != 0;
}
