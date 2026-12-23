// Host test of the V3D image layouts: bijection, CPU copies and Mesa cross-check
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/tiling.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <vector>

#ifdef V3D_MESA_XCHECK
extern "C" {
#include "glue.h"
}
#endif

using namespace fb::v3d;

namespace {

long checks, failures;
std::mt19937 rng;

[[gnu::format(printf, 2, 3)]] bool check(bool ok, const char* fmt, ...)
{
    ++checks;
    if (ok)
        return true;
    if (++failures <= 40) {
        va_list ap;
        va_start(ap, fmt);
        std::fputs("FAIL: ", stdout);
        std::vprintf(fmt, ap);
        std::fputc('\n', stdout);
        va_end(ap);
    }
    return false;
}

uint32_t rnd(uint32_t lo, uint32_t hi) { return std::uniform_int_distribution<uint32_t>(lo, hi)(rng); }

const char* tiling_name(Tiling t)
{
    static const char* const n[] = {"raster", "lt", "ub1", "ub2", "uif", "uif-xor"};
    return n[uint32_t(t)];
}

std::string desc_str(uint32_t ver, const ImageDesc& d)
{
    char b[160];
    std::snprintf(b, sizeof(b), "v%u t%u %ux%ux%u L%u M%u cpp%u blk%ux%u f%#x", ver, uint32_t(d.type),
                  d.width, d.height, d.depth, d.layers, d.levels, d.cpp, d.block_w, d.block_h, d.flags);
    return b;
}

uint32_t full_levels(const ImageDesc& d)
{
    uint32_t m = d.width > d.height ? d.width : d.height;
    if (d.type == ImageType::T3D && d.depth > m)
        m = d.depth;
    return 32 - __builtin_clz(m);
}

const uint32_t kSmall[] = {1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 257};
const uint32_t kBig[] = {1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256,
                         257, 264, 480, 511, 512, 513, 640, 720, 1000, 1023, 1024, 1025, 1080, 1920, 2048, 4095,
                         4096};
const uint32_t kCpp[] = {1, 2, 4, 8, 16};
const uint32_t kVers[] = {42, 71};

// Every pixel of a level maps to its own cpp-aligned bytes inside the slice.
void check_bijection(const Layout& l, uint32_t i, const std::string& what)
{
    const Level& lv = l.level[i];
    const Surface s = level_surface(l, i);
    std::vector<uint8_t> seen(lv.size / l.cpp);
    uint64_t count = 0;
    bool ok = true;
    for (uint32_t y = 0; y < lv.padded_h && ok; ++y)
        for (uint32_t x = 0; x < lv.padded_w && ok; ++x) {
            const uint32_t o = offset_of(s, x, y);
            ok = check(o % l.cpp == 0 && o + l.cpp <= lv.size && !seen[o / l.cpp],
                       "%s level %u %s: pixel %u,%u -> %u (size %u)", what.c_str(), i,
                       tiling_name(lv.tiling), x, y, o, lv.size);
            if (ok)
                seen[o / l.cpp] = 1, ++count;
        }
    if (ok && (lv.tiling != Tiling::Raster || lv.stride == lv.padded_w * l.cpp))
        check(count * l.cpp == lv.size, "%s level %u: %llu pixels cover %u bytes", what.c_str(), i,
              (unsigned long long)count, lv.size);
}

// Structural rules of a whole layout.
void check_layout(const Layout& l, const ImageDesc& d, const std::string& what)
{
    const HwInfo* hw = hw_info(l.ver);
    const uint32_t uw = utile_w(l.cpp), uh = utile_h(l.cpp), bw = ub_w(l.cpp), bh = ub_h(l.cpp);
    const uint32_t cache_rows = hw->page_size / kUifRowBytes * hw->banks;
    check(l.level[0].offset % l.align == 0, "%s: level 0 offset %u align %u", what.c_str(), l.level[0].offset,
          l.align);
    check(l.layer_stride % kTexelAlign == 0 || d.type == ImageType::T3D, "%s: layer stride %u", what.c_str(),
          l.layer_stride);
    check(l.alloc_size == l.size + kTfuReadahead, "%s: alloc size", what.c_str());
    uint64_t prev_end = 0;
    for (uint32_t i = l.levels; i-- > 0;) {
        const Level& lv = l.level[i];
        const uint64_t end = uint64_t(lv.offset) + uint64_t(lv.size) * lv.depth;
        check(lv.offset >= prev_end, "%s: level %u at %u overlaps %llu", what.c_str(), i, lv.offset,
              (unsigned long long)prev_end);
        prev_end = end;
        check(lv.padded_w >= lv.width && lv.padded_h >= lv.height, "%s: level %u padding", what.c_str(), i);
        check(lv.size == lv.padded_h * lv.stride, "%s: level %u size", what.c_str(), i);
        check(lv.ub_pad <= 15, "%s: level %u ub_pad %u exceeds the 4 bit field", what.c_str(), i, lv.ub_pad);
        switch (lv.tiling) {
        case Tiling::Raster:
            break;
        case Tiling::LinearTile:
            check(lv.offset % kUtileBytes == 0 && (lv.padded_w <= uw || lv.padded_h <= uh) &&
                      lv.padded_w % uw == 0 && lv.padded_h % uh == 0,
                  "%s: level %u LT", what.c_str(), i);
            break;
        case Tiling::UBLinear1:
        case Tiling::UBLinear2:
            check(lv.offset % kUifBlockBytes == 0 &&
                      lv.padded_w == (lv.tiling == Tiling::UBLinear1 ? bw : 2 * bw) && lv.padded_h % bh == 0,
                  "%s: level %u UBLINEAR", what.c_str(), i);
            break;
        case Tiling::UifNoXor:
        case Tiling::UifXor: {
            const bool xr = lv.tiling == Tiling::UifXor;
            check(lv.offset % (xr ? hw->page_size : kUifBlockBytes) == 0, "%s: level %u %s offset %u",
                  what.c_str(), i, tiling_name(lv.tiling), lv.offset);
            check(lv.padded_w % (kUifColumnBlocks * bw) == 0 && lv.padded_h % bh == 0 &&
                      ((lv.padded_h / bh) % cache_rows == 0) == xr,
                  "%s: level %u UIF padding %ux%u", what.c_str(), i, lv.padded_w, lv.padded_h);
            break;
        }
        }
    }
    check(prev_end <= l.size, "%s: levels end %llu beyond size %u", what.c_str(), (unsigned long long)prev_end,
          l.size);
    if (d.type != ImageType::T3D) {
        check(l.layer_stride >= prev_end, "%s: layer stride %u below tree end", what.c_str(), l.layer_stride);
        check(uint64_t(l.layer_stride) * (l.layers - 1) + prev_end <= l.size, "%s: last layer beyond size",
              what.c_str());
        check(layer_offset(l, 0, l.layers - 1) == l.level[0].offset + (l.layers - 1) * l.layer_stride,
              "%s: layer offset", what.c_str());
    } else {
        check(layer_offset(l, 0, d.depth - 1) + l.level[0].size <= l.size, "%s: 3D slice beyond size",
              what.c_str());
    }
}

void test_properties()
{
    long layouts = 0;
    for (uint32_t ver : kVers)
        for (uint32_t cpp : kCpp)
            for (uint32_t w : kSmall)
                for (uint32_t h : kSmall)
                    for (uint32_t f : {0u, kLayoutLinear, kLayoutUifLevel0}) {
                        ImageDesc d;
                        d.width = w, d.height = h, d.cpp = cpp, d.flags = f;
                        d.levels = full_levels(d);
                        Layout l;
                        const std::string what = desc_str(ver, d);
                        if (!check(setup_layout(ver, d, l), "%s: setup failed", what.c_str()))
                            continue;
                        ++layouts;
                        check_layout(l, d, what);
                        for (uint32_t i = 0; i < l.levels; ++i)
                            check_bijection(l, i, what);
                    }
    // Heights hitting the UB pad and XOR rules, large, compressed, MSAA, 3D and arrays.
    struct Extra {
        ImageType type;
        uint32_t w, h, d, layers, cpp, bw, bh, flags;
    };
    const Extra extras[] = {
        {ImageType::T2D, 1920, 1080, 1, 1, 4, 1, 1, 0}, {ImageType::T2D, 300, 264, 1, 1, 4, 1, 1, 0},
        {ImageType::T2D, 300, 480, 1, 1, 4, 1, 1, 0},   {ImageType::T2D, 1024, 1024, 1, 1, 16, 1, 1, 0},
        {ImageType::T2D, 2048, 520, 1, 1, 1, 1, 1, 0},  {ImageType::T2D, 640, 480, 1, 1, 4, 1, 1, kLayoutMsaa4x},
        {ImageType::T2D, 33, 17, 1, 1, 8, 1, 1, kLayoutMsaa4x},
        {ImageType::T2D, 1000, 600, 1, 1, 8, 4, 4, 0},  {ImageType::T2D, 1000, 600, 1, 1, 16, 4, 4, 0},
        {ImageType::T2D, 999, 601, 1, 1, 16, 12, 12, 0}, {ImageType::T2D, 517, 333, 1, 1, 16, 5, 5, 0},
        {ImageType::T3D, 64, 48, 17, 1, 4, 1, 1, 0},    {ImageType::T3D, 129, 9, 33, 1, 2, 1, 1, 0},
        {ImageType::T2D, 256, 256, 1, 6, 4, 1, 1, 0},   {ImageType::T2D, 100, 60, 1, 12, 8, 1, 1, 0},
        {ImageType::T1D, 4096, 1, 1, 8, 4, 1, 1, 0},    {ImageType::T1D, 1000, 1, 1, 1, 16, 1, 1, 0},
        {ImageType::T2D, 1000, 77, 1, 3, 4, 1, 1, kLayoutLinear},
    };
    for (uint32_t ver : kVers)
        for (const Extra& e : extras) {
            ImageDesc d;
            d.type = e.type, d.width = e.w, d.height = e.h, d.depth = e.d, d.layers = e.layers;
            d.cpp = e.cpp, d.block_w = e.bw, d.block_h = e.bh, d.flags = e.flags;
            d.levels = (e.flags & kLayoutMsaa4x) ? 1 : full_levels(d);
            Layout l;
            const std::string what = desc_str(ver, d);
            if (!check(setup_layout(ver, d, l), "%s: setup failed", what.c_str()))
                continue;
            ++layouts;
            check_layout(l, d, what);
            for (uint32_t i = 0; i < l.levels; ++i)
                check_bijection(l, i, what);
        }
    std::printf("properties: %ld layouts\n", layouts);
}

// Hand-derived expectations, independent of the layout code paths.
void test_known()
{
    // 4 bpp: utile 4x4, UIF block 8x8, UIF column 32 pixels wide.
    check(utile_w(1) == 8 && utile_h(1) == 8 && utile_w(2) == 8 && utile_h(2) == 4 && utile_w(4) == 4 &&
              utile_h(4) == 4 && utile_w(8) == 4 && utile_h(8) == 2 && utile_w(16) == 2 && utile_h(16) == 2,
          "utile geometry");
    check(uif_offset(4, 10, 0, 1, 0) == 4 && uif_offset(4, 10, 0, 0, 1) == 16 && uif_offset(4, 10, 0, 4, 0) == 64 &&
              uif_offset(4, 10, 0, 0, 4) == 128 && uif_offset(4, 10, 0, 8, 0) == 256 &&
              uif_offset(4, 10, 0, 0, 8) == 1024 && uif_offset(4, 10, 0, 32, 0) == 10 * 1024,
          "UIF addresses");
    check(uif_offset(4, 32, 16, 32, 0) == 32 * 1024 + 16 * 1024 && uif_offset(4, 32, 16, 0, 0) == 0 &&
              uif_offset(4, 32, 16, 32, 128) == 32 * 1024,
          "UIF XOR addresses");
    check(lt_offset(4, 5, 0) == 64 + 4 && lt_offset(4, 0, 9) == 128 + 16 + 0, "LT addresses");
    check(ublinear_offset(4, 2, 8, 0) == 256 && ublinear_offset(4, 2, 0, 8) == 512 &&
              ublinear_offset(4, 1, 0, 8) == 256,
          "UBLINEAR addresses");
    check(!hw_info(33) && hw_info(42)->ver == 42 && hw_info(71)->ver == 71, "versions");

    struct Want {
        uint32_t w, h, cpp, levels;
        Tiling t0;
        uint32_t pad_w0, pad_h0, ub_pad0, size;
    };
    // Sizes worked out from the Mesa rules by hand.
    const Want wants[] = {
        {256, 256, 4, 1, Tiling::UifXor, 256, 256, 0, 262144},    // 32 UB rows: page cache aligned
        {64, 64, 4, 1, Tiling::UifNoXor, 64, 64, 0, 16384},       // 8 rows, inside the page cache
        {300, 264, 4, 1, Tiling::UifNoXor, 320, 304, 5, 389120},  // 33 rows -> 38
        {300, 480, 4, 1, Tiling::UifXor, 320, 512, 4, 655360},    // 60 rows -> 64
        {16, 16, 4, 1, Tiling::UBLinear2, 16, 16, 0, 1024},
        {8, 100, 4, 1, Tiling::UBLinear1, 8, 104, 0, 3328},
        {4, 100, 4, 1, Tiling::LinearTile, 4, 100, 0, 1600},
        {16, 16, 4, 5, Tiling::UBLinear2, 16, 16, 0, 4096 + 1024}, // levels 1-4 LT in the first page
    };
    for (uint32_t ver : kVers)
        for (const Want& w : wants) {
            ImageDesc d;
            d.width = w.w, d.height = w.h, d.cpp = w.cpp, d.levels = w.levels;
            Layout l;
            const std::string what = desc_str(ver, d);
            if (!check(setup_layout(ver, d, l), "%s: setup", what.c_str()))
                continue;
            const Level& lv = l.level[0];
            check(lv.tiling == w.t0 && lv.padded_w == w.pad_w0 && lv.padded_h == w.pad_h0 &&
                      lv.ub_pad == w.ub_pad0 && l.size == w.size,
                  "%s: got %s %ux%u pad %u size %u", what.c_str(), tiling_name(lv.tiling), lv.padded_w,
                  lv.padded_h, lv.ub_pad, l.size);
        }

    // Level 1 page alignment: 1024x1024 4 bpp, level 1 512x512 = 64 UB rows > 26.
    ImageDesc d;
    d.width = d.height = 1024, d.levels = 11;
    Layout l;
    if (check(setup_layout(42, d, l), "1024 mips")) {
        check(l.level[1].offset % 4096 == 0 && l.level[0].offset == l.level[1].offset + 512 * 512 * 4,
              "level 1 page aligned");
        const TexLevel0 t = tex_level0(l);
        check(t.strictly_uif && t.xor_enable && t.ub_pad == 0, "texture level 0 bits");
        check(height_in_ub_or_stride(l, 0) == 128 && uif_height_ub(l, 1) == 64, "height in UB");
        check(rcl_clear_uif_pad(l, 0, 1024) == 0 && rcl_clear_uif_pad(l, 0, 512) == 128, "4.2 clear pad");
        check(setup_layout(71, d, l) && rcl_clear_uif_pad(l, 0, 512) == 0, "7.1 has no clear pad");
    }

    // Invalid descriptions.
    ImageDesc bad;
    bad.cpp = 3;
    check(!setup_layout(42, bad, l), "cpp 3 rejected");
    bad = {}, bad.width = 4, bad.levels = 4;
    check(!setup_layout(42, bad, l), "too many levels rejected");
    bad = {}, bad.width = 64, bad.height = 64, bad.levels = 2, bad.flags = kLayoutMsaa4x;
    check(!setup_layout(42, bad, l), "MSAA mips rejected");
    bad = {}, bad.width = 100, bad.height = 10, bad.flags = kLayoutLinear, bad.row_pitch = 512;
    check(setup_layout(42, bad, l) && l.level[0].stride == 512 && l.size == 5120, "raster row pitch");
    bad = {}, bad.width = 100, bad.height = 100, bad.row_pitch = 1024;
    check(setup_layout(42, bad, l) && l.level[0].padded_w == 256 && l.level[0].tiling == Tiling::UifNoXor,
          "UIF row pitch");
    bad.row_pitch = 1000;
    check(!setup_layout(42, bad, l), "UIF row pitch not a column multiple rejected");
    std::printf("known layouts: done\n");
}

// Random rectangles: store, check placement per pixel, untouched rest, load back.
void test_copies()
{
    long rects = 0;
    for (uint32_t ver : kVers)
        for (int n = 0; n < 1500; ++n) {
            ImageDesc d;
            d.cpp = kCpp[rnd(0, 4)];
            d.width = rnd(1, n % 10 == 0 ? 2000 : 300), d.height = rnd(1, n % 10 == 1 ? 1100 : 300);
            d.flags = rnd(0, 7) == 0 ? kLayoutLinear : 0;
            d.levels = rnd(1, full_levels(d));
            Layout l;
            const std::string what = desc_str(ver, d);
            if (!check(setup_layout(ver, d, l), "%s: setup", what.c_str()))
                continue;
            const uint32_t i = rnd(0, l.levels - 1);
            const Level& lv = l.level[i];
            const Surface s = level_surface(l, i);
            Rect r;
            r.x = rnd(0, lv.padded_w - 1), r.y = rnd(0, lv.padded_h - 1);
            r.w = rnd(1, lv.padded_w - r.x), r.h = rnd(1, lv.padded_h - r.y);
            const uint32_t pitch = r.w * l.cpp + rnd(0, 3) * l.cpp;
            std::vector<uint8_t> src(size_t(pitch) * r.h), back(src.size()), img(lv.size + 64, 0);
            for (auto& b : src)
                b = uint8_t(rnd(1, 255));
            if (!check(store_rect(s, img.data(), src.data(), pitch, r), "%s: store", what.c_str()))
                continue;
            ++rects;
            bool ok = true;
            size_t written = 0;
            for (uint32_t y = 0; y < r.h && ok; ++y)
                for (uint32_t x = 0; x < r.w && ok; ++x)
                    ok = check(!std::memcmp(&img[offset_of(s, r.x + x, r.y + y)], &src[y * pitch + x * l.cpp],
                                            l.cpp),
                               "%s level %u: stored pixel %u,%u", what.c_str(), i, r.x + x, r.y + y);
            for (auto b : img)
                written += b != 0;
            check(written == size_t(r.w) * r.h * l.cpp, "%s level %u: %zu bytes written", what.c_str(), i,
                  written);
            std::fill(back.begin(), back.end(), 0);
            check(load_rect(s, img.data(), back.data(), pitch, r), "%s: load", what.c_str());
            bool same = true;
            for (uint32_t y = 0; y < r.h; ++y)
                same &= !std::memcmp(&back[y * pitch], &src[y * pitch], r.w * l.cpp);
            check(same, "%s level %u: round trip", what.c_str(), i);
            Rect out = r;
            out.w = lv.padded_w - r.x + 1;
            check(!store_rect(s, img.data(), src.data(), pitch, out), "%s: outside rect rejected", what.c_str());
        }
    std::printf("copies: %ld rects\n", rects);
}

#ifdef V3D_MESA_XCHECK

long cmp_layouts, cmp_skipped, cmp_rejected;

void compare_layout(uint32_t ver, const ImageDesc& d, bool gallium)
{
    Layout l;
    const std::string what = std::string(gallium ? "gallium " : "vulkan ") + desc_str(ver, d);
    if (!setup_layout(ver, d, l)) {
        // Only images beyond the 32 bit address space may be rejected (v3dv does too).
        const uint64_t msaa = d.flags & kLayoutMsaa4x ? 4 : 1;
        const uint64_t bytes = uint64_t(d.width) * d.height * d.depth * d.layers * d.cpp * msaa /
                               (d.block_w * d.block_h);
        check(bytes > (uint64_t(3) << 30), "%s: setup failed for %llu bytes", what.c_str(),
              (unsigned long long)bytes);
        ++cmp_rejected;
        return;
    }
    const bool tiled = !(d.flags & kLayoutLinear) && d.type != ImageType::T1D;
    // Gallium page aligns raster mip trees too, krnl uses the 64 byte texel alignment (v3dv).
    if (gallium && !tiled && d.levels > 1) {
        ++cmp_skipped;
        return;
    }
    mesa_layout m{};
    const int type = d.type == ImageType::T1D ? 0 : d.type == ImageType::T3D ? 2 : 1;
    const int msaa = (d.flags & kLayoutMsaa4x) != 0;
    if (gallium)
        mesa_ga_layout(type, d.width, d.height, d.depth, d.layers, d.levels, d.cpp, d.block_w, d.block_h, tiled,
                       msaa, (d.flags & kLayoutUifLevel0) != 0, &m);
    else
        mesa_vk_layout(type, d.width, d.height, d.depth, d.layers, d.levels, d.cpp, d.block_w, d.block_h, tiled,
                       msaa, &m);
    ++cmp_layouts;
    for (uint32_t i = 0; i < d.levels; ++i) {
        const Level& a = l.level[i];
        const mesa_slice& b = m.s[i];
        check(uint32_t(a.tiling) == b.tiling && a.offset == b.offset && a.stride == b.stride &&
                  a.padded_h == b.padded_height && a.size == b.size && a.ub_pad == b.ub_pad,
              "%s level %u: krnl %s off %u stride %u ph %u size %u pad %u, mesa %s off %u stride %u ph %u "
              "size %u pad %u",
              what.c_str(), i, tiling_name(a.tiling), a.offset, a.stride, a.padded_h, a.size, a.ub_pad,
              tiling_name(Tiling(b.tiling)), b.offset, b.stride, b.padded_height, b.size, b.ub_pad);
    }
    check(l.size == m.size && l.layer_stride == m.layer_stride && (gallium || l.align == m.alignment),
          "%s: krnl size %u layer stride %u align %u, mesa %llu %u %u", what.c_str(), l.size, l.layer_stride,
          l.align, (unsigned long long)m.size, m.layer_stride, m.alignment);
}

void for_each_desc(const std::function<void(const ImageDesc&, bool shared_ok)>& fn)
{
    for (uint32_t cpp : kCpp)
        for (uint32_t w : kBig)
            for (uint32_t h : kBig)
                for (uint32_t f : {0u, kLayoutLinear, kLayoutUifLevel0, kLayoutMsaa4x})
                    for (uint32_t layers : {1u, 6u})
                        for (int full = 0; full < 2; ++full) {
                            ImageDesc d;
                            d.width = w, d.height = h, d.cpp = cpp, d.flags = f, d.layers = layers;
                            d.levels = full && !(f & kLayoutMsaa4x) ? full_levels(d) : 1;
                            if (!full || !(f & kLayoutMsaa4x))
                                fn(d, true);
                        }
    for (uint32_t cpp : {1u, 4u, 16u})
        for (uint32_t w : kSmall)
            for (uint32_t h : {1u, 7u, 64u, 129u, 257u})
                for (uint32_t dep : {1u, 2u, 3u, 5u, 8u, 17u, 64u}) {
                    ImageDesc d;
                    d.type = ImageType::T3D, d.width = w, d.height = h, d.depth = dep, d.cpp = cpp;
                    d.levels = full_levels(d);
                    fn(d, true);
                }
    const uint32_t blocks[][3] = {{8, 4, 4}, {16, 4, 4}, {16, 5, 5}, {16, 6, 6}, {16, 8, 8}, {16, 10, 10},
                                  {16, 12, 12}, {16, 8, 5}};
    for (const auto& b : blocks)
        for (uint32_t w : kBig)
            for (uint32_t h : kBig) {
                ImageDesc d;
                d.width = w, d.height = h, d.cpp = b[0], d.block_w = b[1], d.block_h = b[2];
                d.levels = full_levels(d);
                fn(d, true);
            }
    for (uint32_t cpp : kCpp)
        for (uint32_t w : kBig)
            for (uint32_t layers : {1u, 4u}) {
                ImageDesc d;
                d.type = ImageType::T1D, d.width = w, d.cpp = cpp, d.layers = layers;
                d.levels = full_levels(d);
                fn(d, true);
            }
    for (int n = 0; n < 30000; ++n) {
        ImageDesc d;
        d.type = ImageType(rnd(0, 2));
        d.cpp = kCpp[rnd(0, 4)];
        d.width = rnd(1, rnd(0, 3) ? 600 : 4096);
        d.height = d.type == ImageType::T1D ? 1 : rnd(1, rnd(0, 3) ? 600 : 4096);
        d.depth = d.type == ImageType::T3D ? rnd(1, 40) : 1;
        d.layers = d.type == ImageType::T3D ? 1 : rnd(1, 8);
        if (d.type == ImageType::T2D && d.cpp >= 8 && rnd(0, 1))
            d.block_w = d.block_h = d.cpp == 8 ? 4 : rnd(4, 12);
        const uint32_t f = rnd(0, 9);
        d.flags = f == 0 ? kLayoutLinear : f == 1 ? kLayoutUifLevel0 : 0;
        if (f == 2 && d.type == ImageType::T2D && d.block_w == 1)
            d.flags = kLayoutMsaa4x;
        d.levels = d.flags & kLayoutMsaa4x ? 1 : rnd(1, full_levels(d));
        fn(d, true);
    }
}

void test_mesa_layouts()
{
    for (uint32_t ver : kVers)
        for_each_desc([&](const ImageDesc& d, bool) {
            if (!(d.flags & kLayoutUifLevel0))
                compare_layout(ver, d, false);
            compare_layout(ver, d, true);
        });
    std::printf("mesa layouts: %ld compared, %ld raster mip trees skipped (gallium page alignment), "
                "%ld rejected beyond 4 GiB\n", cmp_layouts, cmp_skipped, cmp_rejected);
}

// Byte-exact tiled images from Mesa's v3d_tiling.c and ours, full images and random rects.
void test_mesa_tiling()
{
    long surfaces = 0, rects = 0;
    for (uint32_t cpp : kCpp)
        for (uint32_t w : kSmall)
            for (uint32_t h : kSmall)
                for (uint32_t f : {0u, kLayoutUifLevel0}) {
                    ImageDesc d;
                    d.width = w, d.height = h, d.cpp = cpp, d.flags = f;
                    d.levels = full_levels(d);
                    Layout l;
                    if (!setup_layout(42, d, l))
                        continue;
                    for (uint32_t i = 0; i < l.levels; ++i) {
                        const Level& lv = l.level[i];
                        const Surface s = level_surface(l, i);
                        const uint32_t pitch = lv.padded_w * cpp;
                        std::vector<uint8_t> src(size_t(pitch) * lv.padded_h), a(lv.size), b(lv.size);
                        for (auto& v : src)
                            v = uint8_t(rnd(0, 255));
                        Rect r{0, 0, lv.padded_w, lv.padded_h};
                        for (int k = 0; k < 4; ++k) {
                            if (k) {
                                r.x = rnd(0, lv.padded_w - 1), r.y = rnd(0, lv.padded_h - 1);
                                r.w = rnd(1, lv.padded_w - r.x), r.h = rnd(1, lv.padded_h - r.y);
                            }
                            std::fill(a.begin(), a.end(), 0);
                            std::fill(b.begin(), b.end(), 0);
                            mesa_tile_move(0, a.data(), lv.stride, src.data(), pitch, int(lv.tiling), cpp, lv.padded_h,
                                           r.x, r.y, r.w, r.h);
                            store_rect(s, b.data(), src.data(), pitch, r);
                            check(a == b, "%s level %u %s rect %u,%u %ux%u: store differs from Mesa",
                                  desc_str(42, d).c_str(), i, tiling_name(lv.tiling), r.x, r.y, r.w, r.h);
                            std::vector<uint8_t> la(size_t(pitch) * r.h), lb(la.size());
                            mesa_tile_move(1, a.data(), lv.stride, la.data(), pitch, int(lv.tiling), cpp, lv.padded_h,
                                           r.x, r.y, r.w, r.h);
                            load_rect(s, a.data(), lb.data(), pitch, r);
                            check(la == lb, "%s level %u: load differs from Mesa", desc_str(42, d).c_str(), i);
                            ++rects;
                        }
                        ++surfaces;
                    }
                }
    std::printf("mesa tiling: %ld surfaces, %ld rects\n", surfaces, rects);
}

#endif

} // namespace

int main(int argc, char** argv)
{
    rng.seed(argc > 1 ? uint32_t(std::strtoul(argv[1], nullptr, 0)) : 1);
    test_known();
    test_properties();
    test_copies();
#ifdef V3D_MESA_XCHECK
    test_mesa_layouts();
    test_mesa_tiling();
#else
    std::printf("mesa cross-check: not built\n");
#endif
    std::printf("%ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
