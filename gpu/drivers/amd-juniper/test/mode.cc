// Host checks for the Juniper 1080p plane transition.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/mode.h"
#include "drivers/amd-rdna/test/host_alloc.h"
#include <cassert>
#include <initializer_list>
#include <cstring>

int main() {
    using namespace fb::juniper;
    Device d{};
    constexpr unsigned count = kFullHdBytes / sizeof(uint32_t);
    static uint32_t pixels[count + 2];
    memset(pixels, 0xff, sizeof pixels);
    d.pixels = pixels + 1;
    d.width = 1024;
    d.height = 768;
    d.bpp = 32;
    d.pitch = 4096;
    d.fb_bytes = d.pitch * d.height;
    d.mmio_bytes = 0x7000;
    uint32_t regs[0x13000 / 4]{};
    auto set = [&](unsigned reg, uint32_t value) { regs[reg/4] = value; };
    set(0x4000, 0x68ba1002);
    set(0x402c, 0x23121787);
    set(0x2024, 0x003f0000);
    set(0x6800, 1);
    set(0x6804, 0x0010800a);
    set(0x6818, 1024);
    set(0x6834, 1024);
    set(0x6838, 768);
    set(0x6d08, 1);
    set(0x6d0c, 0x101);
    set(0x6d1c, 0x10001);
    set(0x6d74, 0x04000300);
    set(0x6d78, 0x00400040);
    set(0x6d7c, 0x00240024);
    set(0x6e70, 0x10410311);
    set(0x6e00, 2199);
    set(0x6e1c, 1124);
    set(0x6e04, 0x00c00840);
    set(0x6e34, 0x00290461);
    unsigned frames = 0, writes = 0;
    bool stuck = false, drop = false;
    auto read = [&](unsigned r) { return r == 0x6e98 && !stuck ? ++frames : regs[r/4]; };
    auto write = [&](unsigned r, uint32_t value) {
        if (r == 0x6ef4 && value == 1) {
            for (unsigned i = 1; i <= count; ++i) assert(pixels[i] == 0);
            assert(pixels[0] == UINT32_MAX && pixels[count + 1] == UINT32_MAX);
        }
        ++writes;
        if (r != 0x6ef4) assert(read(0x6ef4) == 1);
        if (drop && r == 0x6818) return;
        set(r, value);
    };
    constexpr unsigned bytes = 1920 * 1080 * 4;
    auto attempt = [&] { return switch_mode(d, bytes, read, write, [](unsigned){}, *timing(1920, 1080)); };
    assert(!switch_mode(d, bytes - 1, read, write, [](unsigned){}, *timing(1920, 1080)));
    for (auto r : {0x402c, 0x6804, 0x6810, 0x6e00, 0x6e34, 0x6ef4}) {
        regs[r/4] ^= 1;
        assert(!attempt());
        regs[r/4] ^= 1;
    }
    assert(!writes);
    for (auto pixel : pixels) assert(pixel == UINT32_MAX);
    uint32_t before[sizeof(regs)/4];
    memcpy(before, regs, sizeof regs);
    stuck = true;
    assert(!attempt() && !memcmp(before, regs, sizeof regs));
    assert(!strcmp(d.mode, "restore-failed"));
    stuck = false;
    drop = true;
    assert(!attempt() && !memcmp(before, regs, sizeof regs));
    assert(!strcmp(d.mode, "rollback"));
    assert(d.width == 1024 && d.height == 768 && d.pitch == 4096 && d.fb_bytes == 4096 * 768);
    drop = false;
    memset(pixels, 0xff, sizeof pixels);
    set(0x6d14, 0x100);
    assert(attempt());
    assert(!strcmp(d.mode, "1080p") && read(0x6d14) == 0x102);
    assert(d.width == 1920 && d.height == 1080 && d.pitch == 7680 && d.fb_bytes == bytes);
    assert(read(0x6818) == 1920 && read(0x6d74) == 0x07800438);
    assert(!read(0x6d08) && !read(0x6d78) && !read(0x6d7c) && !read(0x6ef4) && !read(0x6d44));

    // Replay a 1080p -> XGA -> 1080p transition on the boot TMDS route.
    d.mmio_bytes = sizeof regs;
    set(0x6e70, 0x10400311);
    set(0x6df0, 0x80000000);
    set(0x12c00, 0x01002100);
    set(0x65d8, 0x10f);
    set(0x6760, 0x13133333);
    set(0x6764, 0x04924000);
    set(0x6768, 0x19081401);
    set(0x676c, 0x1b);
    set(0x6774, 0x10101001);
    set(0x4e0, 1);
    set(0x400, 0x2002);
    set(0x404, 0x00580010);
    set(0x408, 8);
    set(0x41c, 0x10);
    set(0x420, 0x00310008);
    set(0x424, 0x091c1704);
    auto change = [&](const Timing& t) {
        return switch_mode(d, bytes, read, [&](unsigned r, uint32_t v) {
            if (r == 0x400 || r == 0x6768 || r == 0x6e00) assert(!(read(0x6e70) & 1));
            if (drop && r == 0x6818) return;
            if (r == 0x420 && !(v & 3)) v |= 0x300000;
            set(r, v);
        }, [](unsigned){}, t);
    };
    set(0x12a70, 1);
    assert(!change(*timing(1024, 768)) && !strcmp(d.mode, "route"));
    set(0x12a70, 0);
    set(0x6774, 0);
    assert(!change(*timing(1024, 768)) && !strcmp(d.mode, "route"));
    set(0x6774, 0x10101001);
    drop = true;
    assert(!change(*timing(1024, 768)) && !strcmp(d.mode, "rollback"));
    assert(d.width == 1920 && read(0x6e00) == 2199 && read(0x408) == 8);
    drop = false;
    assert(change(*timing(1024, 768)) && d.width == 1024 && d.height == 768 && d.pitch == 4096);
    assert(read(0x6e00) == 1343 && read(0x408) == 18 && read(0x6760) == 0x33333);
    assert(change(*timing(1920, 1080)) && d.width == 1920 && d.pitch == 7680);
    assert(read(0x6e00) == 2199 && read(0x408) == 8 && read(0x6760) == 0x13133333);
    for (const auto& t : kTimings) {
        assert(change(t));
        assert(d.pitch == ((t.mode.width * 4 + 255u) & ~255u) && d.fb_bytes == d.pitch * t.mode.height);
        assert(read(0x6818) * 4 == d.pitch && read(0x6834) == t.mode.width);
        assert(read(0x6e00) + 1 == t.mode.htotal && read(0x6e1c) + 1 == t.mode.vtotal);
        assert(read(0x6768) == t.phy_pll && read(0x6774) == t.phy_control);
        assert(bool(read(0x420) >> 31) == t.pll.divide_by_two);
    }
    assert(change(*timing(1920, 1080)) && !(read(0x420) >> 31));
    assert(!timing(1280, 769) && !timing(0, 0));
}
