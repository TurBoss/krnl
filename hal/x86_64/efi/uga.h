// EFI 1.x UGA draw protocol: boot framebuffer of older Intel Macs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hal::uga {

struct Pixel { uint8_t blue, green, red, reserved; };

enum class BltOp : uint32_t { kFill, kRead, kWrite, kCopy };

struct Draw {
    uint64_t (*get_mode)(Draw*, uint32_t* width, uint32_t* height, uint32_t* depth, uint32_t* refresh);
    uint64_t (*set_mode)(Draw*, uint32_t width, uint32_t height, uint32_t depth, uint32_t refresh);
    uint64_t (*blt)(Draw*, Pixel* buf, BltOp op, uint64_t sx, uint64_t sy, uint64_t dx, uint64_t dy,
                    uint64_t w, uint64_t h, uint64_t delta);
};

// Apple's firmware hides text output behind its boot logo in graphics mode.
struct ConsoleControl {
    enum class Mode : uint32_t { kText, kGraphics };
    uint64_t (*get_mode)(ConsoleControl*, Mode* mode, uint8_t* uga_exists, uint8_t* std_in_locked);
    uint64_t (*set_mode)(ConsoleControl*, Mode mode);
    void* lock_std_in;
};

struct PciConfig {
    uint32_t (*read)(uint8_t bus, uint8_t slot, uint8_t func, uint16_t off);
    void (*write)(uint8_t bus, uint8_t slot, uint8_t func, uint16_t off, uint32_t val);
};

struct Framebuffer { uint64_t phys; uint32_t width, height, pitch; };

// A short run of pixels on the screen that can be recognized in video memory.
class Marker {
public:
    static constexpr uint32_t kPixels = 16;

    Marker(Draw* d, uint32_t x, uint32_t y) : d_(d), x_(x), y_(y) {
        ok_ = d_->blt(d_, saved_, BltOp::kRead, x, y, 0, 0, kPixels, 1, 0) == 0;
    }
    ~Marker() {
        if (ok_) (void)d_->blt(d_, saved_, BltOp::kWrite, 0, 0, x_, y_, kPixels, 1, 0);
    }
    Marker(const Marker&) = delete;
    Marker& operator=(const Marker&) = delete;

    bool paint(uint32_t seed) {
        Pixel p[kPixels];
        for (uint32_t i = 0; i < kPixels; ++i) {
            seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
            want_[i] = seed & 0xFFFFFFu;
            p[i] = {static_cast<uint8_t>(seed), static_cast<uint8_t>(seed >> 8), static_cast<uint8_t>(seed >> 16), 0};
        }
        ok_ = ok_ && d_->blt(d_, p, BltOp::kWrite, 0, 0, x_, y_, kPixels, 1, 0) == 0;
        asm volatile("mfence" ::: "memory");
        return ok_;
    }
    bool at(uint64_t phys) const {
        const auto* v = reinterpret_cast<const volatile uint32_t*>(static_cast<uintptr_t>(phys));
        for (uint32_t i = 0; i < kPixels; ++i)
            if ((v[i] & 0xFFFFFFu) != want_[i]) return false;
        return true;
    }

private:
    Draw* d_;
    uint32_t x_, y_;
    bool ok_;
    Pixel saved_[kPixels];
    uint32_t want_[kPixels];
};

// Size of a memory BAR below 4 GiB; decoding is off while the BAR holds the probe value.
inline uint64_t bar_size(const PciConfig& pci, uint8_t bus, uint8_t slot, uint8_t func, uint16_t reg, uint32_t bar) {
    uint64_t flags;
    asm volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    const uint32_t cmd = pci.read(bus, slot, func, 0x04) & 0xFFFFu;
    pci.write(bus, slot, func, 0x04, cmd & ~3u);
    pci.write(bus, slot, func, reg, 0xFFFFFFFFu);
    const uint32_t mask = pci.read(bus, slot, func, reg) & ~0xFu;
    pci.write(bus, slot, func, reg, bar);
    pci.write(bus, slot, func, 0x04, cmd);
    asm volatile("pushq %0; popfq" : : "r"(flags) : "memory", "cc");
    return mask ? uint64_t{~mask} + 1u : 0;
}

// UGA tells neither the address nor the pitch: both follow from where painted pixels show up in the BAR.
inline bool locate(Draw* d, uint64_t bar, uint64_t size, Framebuffer& fb) {
    constexpr uint32_t kAlign = 4096, kMaxPadding = 65536, kRun = Marker::kPixels * 4;
    const uint64_t row = uint64_t{fb.width} * 4, end = bar + size;
    if (row * fb.height > size) return false;
    {
        Marker m(d, 0, 0);
        if (!m.paint(0x4B524E4Cu)) return false;
        fb.phys = bar;
        while (fb.phys + row * fb.height <= end && !m.at(fb.phys)) fb.phys += kAlign;
        if (fb.phys + row * fb.height > end) return false;
        if (!m.paint(0x1D872B41u) || !m.at(fb.phys)) return false; // a stale copy does not follow
    }
    uint64_t pitch = row;
    {
        Marker m(d, 0, 1);
        if (!m.paint(0x2545F491u)) return false;
        while (pitch <= row + kMaxPadding && fb.phys + pitch + kRun <= end && !m.at(fb.phys + pitch)) pitch += 4;
        if (pitch > row + kMaxPadding || fb.phys + pitch * fb.height > end) return false;
    }
    // A tiled surface matches at the top left only.
    const uint32_t x = fb.width - Marker::kPixels;
    const uint32_t rows[] = {fb.height / 2, fb.height - 1};
    for (uint32_t y : rows) {
        Marker m(d, x, y);
        if (!m.paint(0x9E3779B9u + y) || !m.at(fb.phys + pitch * y + x * 4u)) return false;
    }
    fb.pitch = static_cast<uint32_t>(pitch);
    return true;
}

// Only prefetchable BARs are read: those hold video memory, the others registers.
inline bool probe_function(Draw* d, const PciConfig& pci, uint8_t bus, uint8_t slot, uint8_t func, Framebuffer& fb) {
    if (pci.read(bus, slot, func, 0x08) >> 24 != 0x03u || !(pci.read(bus, slot, func, 0x04) & 2u)) return false;
    for (uint16_t reg = 0x10; reg < 0x28; reg += 4) {
        const uint32_t bar = pci.read(bus, slot, func, reg);
        const bool is64 = (bar & 7u) == 4u;
        const uint16_t at = reg;
        if (is64) reg += 4;
        if ((bar & 1u) || !(bar & 8u) || !(bar & ~0xFu)) continue;
        if (is64 && pci.read(bus, slot, func, reg) != 0) continue;
        if (locate(d, bar & ~0xFu, bar_size(pci, bus, slot, func, at, bar), fb)) return true;
    }
    return false;
}

// fb.width and fb.height are valid whenever the protocol reports a mode.
inline bool probe(Draw* d, const PciConfig& pci, Framebuffer& fb) {
    uint32_t depth = 0, refresh = 0;
    fb = {};
    if (d->get_mode(d, &fb.width, &fb.height, &depth, &refresh) != 0 || fb.width < 64 || fb.height < 64) return false;
    for (uint32_t bus = 0; bus < 256; ++bus)
        for (uint8_t slot = 0; slot < 32; ++slot) {
            const auto b = static_cast<uint8_t>(bus);
            if ((pci.read(b, slot, 0, 0) & 0xFFFFu) == 0xFFFFu) continue;
            const uint8_t funcs = (pci.read(b, slot, 0, 0x0C) >> 16 & 0x80u) ? 8 : 1;
            for (uint8_t f = 0; f < funcs; ++f)
                if ((pci.read(b, slot, f, 0) & 0xFFFFu) != 0xFFFFu && probe_function(d, pci, b, slot, f, fb)) return true;
        }
    return false;
}

} // namespace hal::uga
