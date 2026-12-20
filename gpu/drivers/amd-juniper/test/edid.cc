// Host tests for the Juniper HDMI mode filter.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/edid.h"
#include "drivers/amd-rdna/test/host_alloc.h"
#include <cassert>
#include <cstring>

static void checksum(uint8_t* p) {
    p[127] = 0;
    for (unsigned i = 0; i < 127; ++i) p[127] -= p[i];
}

int main() {
    using fb::juniper::parse_edid;
    uint8_t raw[256]{};
    memset(raw + 1, 255, 6);
    raw[18] = 1;
    raw[19] = 3;
    raw[20] = 0x80;
    raw[24] = 2;
    raw[35] = 0x21; // VGA and SVGA established at 60 Hz
    raw[38] = 129;
    raw[39] = 0x80; // 1280x1024 at 60 Hz
    raw[40] = 1600 / 8 - 31; raw[41] = 0xc0; // 16:9
    raw[42] = 1680 / 8 - 31; raw[43] = 0; // 16:10
    raw[44] = 1400 / 8 - 31; raw[45] = 0x40; // 4:3
    raw[126] = 1;
    constexpr uint8_t xga[] = {0x64, 0x19, 0, 0x40, 0x41, 0, 0x26, 0x30, 24, 136, 0x36, 0, 64, 240, 16, 0, 0, 0x18};
    memcpy(raw + 54, xga, sizeof xga);
    checksum(raw);
    auto* cta = raw + 128;
    constexpr uint8_t video[] = {2, 3, 8, 0, 0x43, 4, 0x90, 5};
    memcpy(cta, video, sizeof video);
    checksum(cta);
    auto parse = [&] { return parse_edid(raw, sizeof raw); };
    auto e = parse();
    assert(e.valid && e.bytes == 256 && e.preferred_width == 1024 && e.preferred_height == 768);
    assert(e.supports(640, 480) && e.supports(800, 600) && e.supports(1024, 768));
    assert(e.supports(1280, 1024) && e.supports(1280, 720) && e.supports(1920, 1080));
    assert(!e.supports(1920, 720));
    assert(e.supports(1600, 900) && e.supports(1680, 1050) && e.supports(1400, 1050));
    assert(!parse_edid(nullptr, 256).valid && !parse_edid(raw, 127).valid);
    assert(parse_edid(raw, 255).bytes == 128 && !parse_edid(raw, 255).supports(1920, 1080));
    raw[54 + 17] |= 0x80; // interlaced
    raw[39] |= 15; // 75 Hz
    checksum(raw);
    e = parse();
    assert(!e.supports(1024, 768) && !e.supports(1280, 1024));
    assert(e.preferred_width == 1920 && e.preferred_height == 1080);
    cta[6] = 5; // 1080i
    checksum(cta);
    assert(!parse().supports(1920, 1080));
    cta[4] = 0x44; // video block extends past the DTD offset
    checksum(cta);
    assert(!parse().supports(1280, 720));
    cta[4] = 0x43; // invalidate extension checksum
    assert(parse().bytes == 128 && !parse().supports(1280, 720));
    raw[126] = 0;
    checksum(raw);
    checksum(cta);
    assert(parse().bytes == 128 && parse().supports(640, 480));
    raw[18] ^= 1;
    assert(!parse().valid);
    raw[0] = 1;
    raw[18] = 1;
    checksum(raw);
    assert(!parse().valid);
}
