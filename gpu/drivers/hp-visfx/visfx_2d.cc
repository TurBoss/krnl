// HP VISUALIZE-FX: 2D fills and copies on surfaces the card holds (the screen and drawn targets); others stay with the
// CPU, which reaches host memory faster than the card's data port
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/hp-visfx/visfx.h"

namespace fb::visfx {

namespace {

// A mirror with a card copy that covers the rectangle, current on the card
Mirror* card_target(VisfxDev* d, uint64_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (d->dead || !w || !h) return nullptr;
    Mirror* m = mirror_find(d, off, pitch);
    if (!m || !m->card.valid() || x + w > m->w || y + h > m->h || x + w < x || y + h < y) return nullptr;
    return mirror_prepare(d, *m, y, y + h) ? m : nullptr;
}

bool fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    VisfxDev* d = dev_of(self);
    Mirror* m = bytes == 4 ? card_target(d, a.off, a.pitch, a.x, a.y, w, h) : nullptr;
    if (!m) return false;
    fill(d, m->card, a.x, a.y, w, h, pixel, ~0u);
    mirror_drawn(d, *m, a.x, a.y, a.x + w, a.y + h);
    return true;
}

bool copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    VisfxDev* d = dev_of(self);
    if (bytes != 4) return false;
    Mirror* s = card_target(d, src.off, src.pitch, src.x, src.y, w, h);
    if (!s) return false;
    const Surface from = s->card;
    Mirror* m = card_target(d, dst.off, dst.pitch, dst.x, dst.y, w, h);
    if (!m) return false;
    copy(d, m->card, dst.x, dst.y, from, src.x, src.y, w, h);
    mirror_drawn(d, *m, dst.x, dst.y, dst.x + w, dst.y + h);
    return true;
}

bool fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    return fill_area(self, {off, pitch_px * 4, x, y}, w, h, 4, rgb);
}

bool blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    return copy_area(self, {dst, pitch_px * 4, dx, dy}, {src, pitch_px * 4, sx, sy}, w, h, 4);
}

// The CPU wrote memory a card copy may hold: host bands newer
void cpu_wrote(FbDev* self, uint64_t off, uint64_t bytes) {
    VisfxDev* d = dev_of(self);
    for (Mirror& m : d->mirrors) {
        if (off >= m.off + uint64_t{m.pitch} * m.h || m.off >= off + bytes) continue;
        const uint32_t y0 = off > m.off ? static_cast<uint32_t>((off - m.off) / m.pitch) : 0;
        const uint64_t end = (off + bytes - m.off + m.pitch - 1) / m.pitch;
        for (uint32_t b = y0 / kBandRows; b * kBandRows < end && b < m.nbands; ++b) m.bands[b].state = Band::kStale;
    }
}

// Ordered with card work: bands the write reaches come back first, partial rows keep their other pixels
bool pipe_write(FbDev* self, uint64_t dst, const void* data, uint32_t bytes) {
    VisfxDev* d = dev_of(self);
    if (dst + bytes > self->vram_bytes) return false;
    for (Mirror& m : d->mirrors) {
        if (dst >= m.off + uint64_t{m.pitch} * m.h || m.off >= dst + bytes) continue;
        const uint32_t y0 = dst > m.off ? static_cast<uint32_t>((dst - m.off) / m.pitch) : 0;
        mirror_sync_rows(d, m, y0, static_cast<uint32_t>((dst + bytes - m.off + m.pitch - 1) / m.pitch));
    }
    __builtin_memcpy(host(d, dst), data, bytes);
    cpu_wrote(self, dst, bytes);
    return true;
}

bool pipe_copy(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes) {
    VisfxDev* d = dev_of(self);
    if (dst + bytes > self->vram_bytes || src + bytes > self->vram_bytes) return false;
    for (Mirror& m : d->mirrors)
        if (src < m.off + uint64_t{m.pitch} * m.h && m.off < src + bytes) mirror_sync(d, m);
    return pipe_write(self, dst, host(d, src), static_cast<uint32_t>(bytes));
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = fill_rect, b.hw_blit_2d = blit_2d, b.hw_fill_area = fill_area, b.hw_copy_area = copy_area;
    b.pipe_2d_host = true;
    b.pipe_cpu_wrote = cpu_wrote, b.pipe_write = pipe_write, b.pipe_copy = pipe_copy;
}

} // namespace fb::visfx
