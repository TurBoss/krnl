// Host unit tests for wm::Region<64> occlusion culling and rect clipping
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "region.h"

#include <cstdio>
#include <cstdlib>

namespace {

int64_t region_area(const wm::Region<64>& reg) {
    int64_t total = 0;
    for (size_t i = 0; i < reg.count; ++i) {
        const wm::Rect& r = reg.rects[i];
        if (r.empty()) {
            std::fprintf(stderr, "FAIL: empty rect in region\n");
            std::exit(1);
        }
        total += int64_t{r.width()} * int64_t{r.height()};
        for (size_t j = i + 1; j < reg.count; ++j) {
            if (!wm::intersect(r, reg.rects[j]).empty()) {
                std::fprintf(stderr, "FAIL: overlapping rects in region (%d,%d-%d,%d) vs (%d,%d-%d,%d)\n",
                             r.x0, r.y0, r.x1, r.y1,
                             reg.rects[j].x0, reg.rects[j].y0, reg.rects[j].x1, reg.rects[j].y1);
                std::exit(1);
            }
        }
    }
    return total;
}

void expect_eq(int64_t got, int64_t want, const char* name) {
    if (got != want) {
        std::fprintf(stderr, "FAIL %s: got %lld, want %lld\n", name,
                     static_cast<long long>(got), static_cast<long long>(want));
        std::exit(1);
    }
}

void test_center_cutout() {
    wm::Region<64> r{};
    r.set({0, 0, 1000, 1000});
    r.subtract({200, 200, 600, 600});
    expect_eq(static_cast<int64_t>(r.count), 4, "center_cutout.count");
    expect_eq(region_area(r), 1000 * 1000 - 400 * 400, "center_cutout.area");
}

void test_side_by_side_windows() {
    const wm::Rect screen{0, 0, 1024, 768};
    const wm::Rect win1{24, 24, 472, 472};
    const wm::Rect win2{500, 24, 948, 472};

    wm::Region<64> bg{};
    bg.set(screen);
    bg.subtract(win1);
    bg.subtract(win2);
    const int64_t expected_bg = int64_t{1024} * 768 - 2 * int64_t{448} * 448;
    expect_eq(region_area(bg), expected_bg, "side_by_side.bg_area");

    wm::Region<64> vis1{}, vis2{};
    vis1.set(win1);
    vis1.subtract(win2); // non-overlapping
    vis2.set(win2);
    expect_eq(region_area(vis1), int64_t{448} * 448, "side_by_side.win1_area");
    expect_eq(region_area(vis2), int64_t{448} * 448, "side_by_side.win2_area");
}

void test_overlapping_zorder() {
    const wm::Rect screen{0, 0, 800, 600};
    const wm::Rect bottom{100, 100, 500, 400}; // 400x300 = 120000
    const wm::Rect top{300, 200, 600, 500};    // 300x300 = 90000; overlap = 200x200 = 40000

    wm::Region<64> vis_top{}, vis_bot{}, vis_bg{};
    vis_top.set(wm::intersect(top, screen));
    vis_bot.set(wm::intersect(bottom, screen));
    vis_bot.subtract(top);

    vis_bg.set(screen);
    vis_bg.subtract(top);
    vis_bg.subtract(bottom);

    expect_eq(region_area(vis_top), 90000, "zorder.top");
    expect_eq(region_area(vis_bot), 120000 - 40000, "zorder.bot");
    expect_eq(region_area(vis_bg), 800 * 600 - (90000 + 120000 - 40000), "zorder.bg");
}

void test_full_occlusion_and_intersect() {
    wm::Region<64> r{};
    r.set({10, 10, 110, 110});
    r.subtract({0, 0, 200, 200});
    expect_eq(r.empty() ? 1 : 0, 1, "full_occlusion.empty");

    r.set({0, 0, 100, 100});
    r.subtract({20, 20, 80, 80});
    r.intersect_with({50, 0, 100, 100});
    // Right half of the 100x100 square (50x100 = 5000) minus right half of the cutout (30x60 = 1800)
    expect_eq(region_area(r), 5000 - 1800, "intersect_with.area");
}

} // namespace

int main() {
    test_center_cutout();
    test_side_by_side_windows();
    test_overlapping_zorder();
    test_full_occlusion_and_intersect();
    std::printf("wm::Region tests: PASS\n");
    return 0;
}
