// Evergreen CRTC0 scanout. Register layout from Linux radeon/evergreen_reg.h,
// scaler bypass sequence from this board's AtomBIOS EnableScaler command.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "dma.h"
#include "pixel_clock.h"

namespace fb::juniper {

constexpr uint32_t kFullHdBytes = 1920 * 1080 * 4;

// Only the primary, linear boot surface on the tested Juniper board.
template<class Read, class Write, class Delay>
bool switch_mode(Device& d, uint64_t mapped, Read read, Write write, Delay delay, const Timing& target) {
    const auto& m = target.mode;
    const uint32_t width = m.width, height = m.height;
    // GL back buffers share scanout pitch. Evergreen requires 256-byte rows.
    const uint32_t pitch = ((width + 63u) & ~63u) * 4, bytes = pitch * height;
    d.mode = "layout";
    d.mode_reg = 0;
    if (!timing(d.width, d.height) || timing(width, height) != &target ||
        (d.pitch != d.width * 4 && d.pitch != ((d.width + 63u) & ~63u) * 4) || d.bpp != 32 ||
        !d.pixels || d.boot_offset || mapped < bytes || d.mmio_bytes < 0x6efc ||
        reinterpret_cast<uintptr_t>(d.pixels) > UINTPTR_MAX - (bytes - 1)) return false;
    static_assert(kFullHdBytes <= kScratch);
    d.mode = "timing";
    if (read(0x4000) != 0x68ba1002 || read(0x402c) != 0x23121787 ||
        (read(0x6e70) & 0x1000001) != 1 || (read(0x6e74) & 0x100)) return false;
    const Timing* old = nullptr;
    for (const auto& t : kTimings)
        if (read(0x6e00) + 1 == t.mode.htotal && read(0x6e1c) + 1 == t.mode.vtotal &&
            read(0x6e04) == t.hblank() && read(0x6e34) == t.vblank()) old = &t;
    if (!old) return false;
    const bool retime = old != &target;
    d.mode = "plane";
    const uint32_t loc = read(0x2024);
    const uint64_t base = uint64_t{loc & 0xffff} << 24;
    if (loc == UINT32_MAX || (loc >> 16) < (loc & 0xffff) || read(0x6800) != 1 ||
        read(0x6804) != 0x0010800a || read(0x6810) != uint32_t(base) || read(0x681c) != base >> 32 ||
        read(0x6818) != d.pitch / 4 || read(0x6824) || read(0x6828) || read(0x682c) || read(0x6830) ||
        read(0x6834) != d.width || read(0x6838) != d.height || (read(0x6b00) & 1) ||
        read(0x6d70) || read(0x6d74) != ((d.width << 16) | d.height) || read(0x6844) || read(0x6d44) ||
        read(0x6ef4) || read(0x6ef8) || (read(0x6ed8) & 1)) return false;

    struct Change { uint32_t reg, value, mask = UINT32_MAX, saved = 0; };
    Change changes[] = {
        {0x6818, pitch / 4}, {0x6834, width}, {0x6838, height}, // pitch in pixels, X/Y end
        {0x6b04, height}, {0x6d74, (width << 16) | height}, // desktop and viewport
        {0x6d78, 0}, {0x6d7c, 0}, // left/right and top/bottom overscan
        {0x6d50, 0, 0xff}, {0x6d14, 2, 0xff}, // scaler bypass
        {0x6d08, 0, 0xff}, {0x6d0c, 0}, {0x6d1c, 0},
    };
    for (auto& c : changes) {
        c.saved = read(c.reg);
        if (c.saved == UINT32_MAX) return false;
        c.value |= c.saved & ~c.mask;
    }
    Change timings[] = {
        {0x6e00, m.htotal - 1u}, {0x6e04, target.hblank()},
        {0x6e08, uint32_t(m.hsync_end - m.hsync_start) << 16}, {0x6e0c, !!(m.flags & abi::kDrmModeFlagNHSync)},
        {0x6e1c, m.vtotal - 1u}, {0x6e34, target.vblank()},
        {0x6e38, uint32_t(m.vsync_end - m.vsync_start) << 16}, {0x6e3c, !!(m.flags & abi::kDrmModeFlagNVSync)},
    };
    const auto control = read(0x6e70), blank = read(0x6e74), pipe = read(0x6df0);
    if (retime && d.mmio_bytes < 0x12c04) return false;
    const auto encoder = retime ? read(0x12c00) : 0;
    // Transmitter F uses the high-clock drive profile at 146.25 and 148.5 MHz.
    const bool hd = target.phy_pll == 0x19081401, old_hd = old->phy_pll == 0x19081401;
    Change link[] = {
        {0x6760, hd ? (encoder == 0x01002100 ? 0x13133333u : 0x03133333u) : 0x00033333u},
        {0x6764, hd ? 0x04924000u : 0x00924000u},
        {0x6768, target.phy_pll}, {0x676c, target.phy_config}, {0x6774, target.phy_control},
    };
    const auto phy = read(0x6774);
    if (retime) {
        d.mode = "route";
        if ((encoder != 0x01002100 && encoder != 0x01003100) || read(0x65d8) != 0x10f ||
            phy != old->phy_control || pipe != 0x80000000 || read(0x6ea4) ||
            (read(0x500) & 255) || (read(0x4e0) & 255) != 1) return false;
        constexpr uint32_t other_heads[] = {0xc00, 0x9800, 0xa400, 0xb000, 0xbc00};
        for (auto off : other_heads)
            if (read(0x6e70 + off) & 0x10001) return false;
        for (auto& c : timings) {
            c.saved = read(c.reg);
            if (c.saved == UINT32_MAX) return false;
        }
        for (auto& c : link) c.saved = read(c.reg);
        if (link[0].saved != (old_hd ? (encoder == 0x01002100 ? 0x13133333u : 0x03133333u) : 0x00033333u) ||
            link[1].saved != (old_hd ? 0x04924000u : 0x00924000u) ||
            link[2].saved != old->phy_pll || link[3].saved != old->phy_config) return false;
    }
    auto start = [&] {
        write(0x6df0, pipe);
        write(0x6e70, control);
        write(0x6e74, blank);
    };
    auto apply = [&](bool rollback) {
        if (retime) {
            write(0x6e74, blank | 0x100);
            delay(18000);
            write(0x6e70, (control | 0x300) & ~1u);
            for (unsigned i = 0; i < 200000 && (read(0x6e70) & 0x10000); ++i) {}
            if (read(0x6e70) & 0x10001) {
                start();
                d.mode = "stop";
                return false;
            }
            write(0x6df0, 0);
            if (!set_pixel_clock(read, write, delay, rollback ? old->pll : target.pll)) {
                start();
                d.mode = "pll";
                return false;
            }
            // AtomBIOS DIG transmitter F, using only its stock TMDS profiles.
            auto value = [&](const Change& c) { return rollback ? c.saved : c.value; };
            write(0x6768, read(0x6768) & ~1u);
            delay(10);
            write(0x6774, phy & ~1u);
            delay(10);
            write(0x6760, value(link[0]));
            write(0x6764, value(link[1]));
            write(0x6768, value(link[2]) & ~1u);
            write(0x676c, value(link[3]));
            write(0x6774, value(link[4]));
            delay(15);
            write(0x6768, value(link[2]));
            delay(10);
            for (const auto& c : timings) write(c.reg, value(c));
        }
        write(0x6ef4, 1); // CRTC master update lock
        write(0x6d44, 1u << 16); // scaler update lock
        for (const auto& c : changes) write(c.reg, rollback ? c.saved : c.value);
        write(0x6d44, 0);
        write(0x6ef4, 0);
        if (retime) {
            start();
            delay(20000); // Let the restarted CRTC latch the first complete frame.
        }
        const auto frame = read(0x6e98);
        for (unsigned i = 0; i < 200000; ++i) {
            const auto now = read(0x6e98);
            if (now == frame || now == UINT32_MAX || (read(0x6ed8) & 1) ||
                (read(0x6ef4) & 1) || (read(0x6d44) & (1u << 16))) continue;
            auto verified = [&](const auto& group) {
                for (const auto& c : group) {
                    const auto observed = read(c.reg);
                    if (observed == (rollback ? c.saved : c.value)) continue;
                    d.mode_reg = c.reg;
                    d.mode_value = observed;
                    return false;
                }
                return true;
            };
            return verified(changes) && (!retime || (verified(timings) && verified(link)));
        }
        return false;
    };
    // The old VBE rows have a different stride, and the rest of this
    // surface can still contain pixels from a previous boot. Drain the
    // write-combined clear before the display engine sees the new pitch.
    for (uint32_t i = 0; i < bytes / 4; ++i) d.pixels[i] = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    d.mode = nullptr;
    if (!apply(false)) {
        if (d.mode) return false;
        d.mode = apply(true) ? "rollback" : "restore-failed";
        return false;
    }
    d.mode = target.name;
    d.width = width;
    d.height = height;
    d.pitch = pitch;
    d.fb_bytes = bytes;
    return true;
}

} // namespace fb::juniper
