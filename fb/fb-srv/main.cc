#include "abi/drm.h"
#include "common/ring_client.h"
#include "drivers/fb_drv.h"

namespace {

uintptr_t shm_va_base() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000120000ULL;
#else
    return 0x10120000U;
#endif
}

constexpr size_t kMaxMappedShm = 64;
uintptr_t g_shm_va[kMaxMappedShm];

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id) {
    if (shm_id == 0 || shm_id >= kMaxMappedShm) return nullptr;
    if (g_shm_va[shm_id] == 0) {
        const uintptr_t va = shm_va_base() + static_cast<uintptr_t>(shm_id) * 4096;
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, shm_id, va, 4096, 0, 200)) != 0) {
            return nullptr;
        }
        g_shm_va[shm_id] = va;
    }
    return reinterpret_cast<char*>(g_shm_va[shm_id]);
}

bool starts_with(const char* s, size_t len, const char* pre) {
    size_t i = 0;
    while (pre[i] != '\0') {
        if (i >= len || s[i] != pre[i]) return false;
        ++i;
    }
    return true;
}

uint32_t parse_dec(const char* s, size_t len, size_t* pos) {
    while (*pos < len && s[*pos] == ' ') ++(*pos);
    uint32_t v = 0;
    while (*pos < len && s[*pos] >= '0' && s[*pos] <= '9') {
        v = v * 10u + static_cast<uint32_t>(s[*pos] - '0');
        ++(*pos);
    }
    return v;
}

uint32_t parse_hex32(const char* s, size_t len, size_t* pos) {
    while (*pos < len && s[*pos] == ' ') ++(*pos);
    if (*pos + 1 < len && s[*pos] == '0' && (s[*pos + 1] == 'x' || s[*pos + 1] == 'X')) *pos += 2;
    uint32_t v = 0;
    while (*pos < len) {
        const char c = s[*pos];
        uint32_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(10 + c - 'A');
        else break;
        v = (v << 4) | d;
        ++(*pos);
    }
    return v;
}

void fb_fill_rect(fb::FbDev* dev, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    if (!dev || !dev->pixels) return;
    if (x >= dev->width || y >= dev->height) return;
    if (x + w > dev->width) w = dev->width - x;
    if (y + h > dev->height) h = dev->height - y;
    const uint32_t stride = (dev->pitch >= dev->width * 4u) ? (dev->pitch / 4u) : dev->width;
    if (dev->hw_fill_rect && dev->hw_fill_rect(dev, 0u, stride, x, y, w, h, rgb)) return;
    const uint32_t px = abi::cpu_to_le32(rgb & 0x00FFFFFFu);
    for (uint32_t row = y; row < y + h; ++row) {
        volatile uint32_t* line = dev->pixels + row * stride;
        for (uint32_t col = x; col < x + w; ++col) {
            line[col] = px;
        }
    }
}

void fb_scroll_up(fb::FbDev* dev, uint32_t dy, uint32_t rgb) {
    if (!dev || !dev->pixels || dy == 0) return;
    if (dy >= dev->height) {
        fb_fill_rect(dev, 0, 0, dev->width, dev->height, rgb);
        return;
    }
    const uint32_t stride = (dev->pitch >= dev->width * 4u) ? (dev->pitch / 4u) : dev->width;
    if (dev->hw_blit_2d &&
        dev->hw_blit_2d(dev, 0u, 0u, stride, 0u, 0u, 0u, dy, dev->width, dev->height - dy)) {
        fb_fill_rect(dev, 0, dev->height - dy, dev->width, dy, rgb);
        return;
    }
    for (uint32_t row = 0; row + dy < dev->height; ++row) {
        volatile uint32_t* dst = dev->pixels + row * stride;
        const volatile uint32_t* src = dev->pixels + (row + dy) * stride;
        for (uint32_t col = 0; col < dev->width; ++col) {
            dst[col] = src[col];
        }
    }
    fb_fill_rect(dev, 0, dev->height - dy, dev->width, dy, rgb);
}

// --- DRM / GEM / KMS / 2D-3D Command Stream Engine ---

struct GemBo {
    bool      used     = false;
    uint32_t  handle   = 0;
    uint32_t  flags    = 0;
    uint32_t  width    = 0;
    uint32_t  height   = 0;
    uint32_t  pitch    = 0;
    uint32_t  bpp      = 32;
    uint32_t  size     = 0;
    uint32_t  shm_id   = 0;
    uint32_t  vram_off = 0;
    bool      is_kmap  = false;
    volatile uint32_t* pixels = nullptr;
};

constexpr size_t kMaxGemBos = 16;
GemBo    g_gem_bos[kMaxGemBos];
uint32_t g_next_gem_handle = 1;
uint32_t g_active_crtc_handle = abi::kDrmHandleScanout;
uint32_t g_drm_fence_seq = 0;
uint32_t g_vram_next_off = 0;
abi::DrmResp g_last_drm_resp{};

struct SurfaceView {
    volatile uint32_t* pixels = nullptr;
    uint32_t width    = 0;
    uint32_t height   = 0;
    uint32_t stride   = 0; // pixels per row
    uint32_t vram_off = 0;
    bool     is_vram  = false;
};

bool resolve_surface(fb::FbDev* dev, uint32_t handle, SurfaceView* out) {
    if (!dev || !dev->pixels) return false;
    if (handle == abi::kDrmHandleScanout) {
        out->pixels   = dev->pixels;
        out->width    = dev->width;
        out->height   = dev->height;
        out->stride   = (dev->pitch >= dev->width * 4u) ? (dev->pitch / 4u) : dev->width;
        out->vram_off = 0u;
        out->is_vram  = dev->hw_present;
        return true;
    }
    for (size_t i = 0; i < kMaxGemBos; ++i) {
        if (g_gem_bos[i].used && g_gem_bos[i].handle == handle && g_gem_bos[i].pixels) {
            out->pixels   = g_gem_bos[i].pixels;
            out->width    = g_gem_bos[i].width;
            out->height   = g_gem_bos[i].height;
            out->stride   = (g_gem_bos[i].pitch >= g_gem_bos[i].width * 4u)
                                ? (g_gem_bos[i].pitch / 4u) : g_gem_bos[i].width;
            out->vram_off = g_gem_bos[i].vram_off;
            out->is_vram  = ((g_gem_bos[i].flags & (abi::kGemFlagVram | abi::kGemFlagScanout)) != 0u) && dev->hw_present;
            return true;
        }
    }
    return false;
}

void surf_fill_rect(fb::FbDev* dev, const SurfaceView& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    if (!s.pixels || x >= s.width || y >= s.height) return;
    if (x + w > s.width) w = s.width - x;
    if (y + h > s.height) h = s.height - y;
    if (s.is_vram && dev->hw_fill_rect &&
        dev->hw_fill_rect(dev, s.vram_off, s.stride, x, y, w, h, rgb)) {
        return;
    }
    const uint32_t px = abi::cpu_to_le32(rgb & 0x00FFFFFFu);
    for (uint32_t row = y; row < y + h; ++row) {
        volatile uint32_t* line = s.pixels + row * s.stride;
        for (uint32_t col = x; col < x + w; ++col) {
            line[col] = px;
        }
    }
}

void surf_blit_2d(fb::FbDev* dev, const SurfaceView& dst, const SurfaceView& src,
                  uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!dst.pixels || !src.pixels) return;
    if (dx >= dst.width || dy >= dst.height || sx >= src.width || sy >= src.height) return;
    if (dx + w > dst.width)  w = dst.width - dx;
    if (sx + w > src.width)  w = src.width - sx;
    if (dy + h > dst.height) h = dst.height - dy;
    if (sy + h > src.height) h = src.height - sy;
    if (dst.is_vram && src.is_vram && dst.stride == src.stride && dev->hw_blit_2d &&
        dev->hw_blit_2d(dev, dst.vram_off, src.vram_off, dst.stride, dx, dy, sx, sy, w, h)) {
        return;
    }
    for (uint32_t row = 0; row < h; ++row) {
        volatile uint32_t* dline = dst.pixels + (dy + row) * dst.stride + dx;
        const volatile uint32_t* sline = src.pixels + (sy + row) * src.stride + sx;
        for (uint32_t col = 0; col < w; ++col) {
            dline[col] = sline[col];
        }
    }
}

void surf_blit_mono1bpp(fb::FbDev* dev, const SurfaceView& s,
                        uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        uint32_t fg_rgb, uint32_t bg_rgb,
                        const uint8_t* bits, size_t bits_len) {
    if (!s.pixels || !bits || w == 0 || h == 0 || (w & 7u) != 0u) return;
    if (x + w > s.width || y + h > s.height) return;
    const size_t row_bytes = w / 8u;
    if (bits_len < row_bytes * h) return;
    if (s.is_vram && dev->hw_blit_mono1bpp &&
        dev->hw_blit_mono1bpp(dev, s.vram_off, s.stride, x, y, w, h, fg_rgb, bg_rgb, bits, bits_len)) {
        return;
    }
    const uint32_t fg = abi::cpu_to_le32(fg_rgb & 0x00FFFFFFu);
    const uint32_t bg = abi::cpu_to_le32(bg_rgb & 0x00FFFFFFu);
    for (uint32_t r = 0; r < h; ++r) {
        volatile uint32_t* dst = s.pixels + (y + r) * s.stride + x;
        const uint8_t* src_row = bits + r * row_bytes;
        for (size_t bx = 0; bx < row_bytes; ++bx) {
            const uint8_t m = src_row[bx];
            volatile uint32_t* p = dst + bx * 8u;
            p[0] = (m & 0x80u) ? fg : bg;
            p[1] = (m & 0x40u) ? fg : bg;
            p[2] = (m & 0x20u) ? fg : bg;
            p[3] = (m & 0x10u) ? fg : bg;
            p[4] = (m & 0x08u) ? fg : bg;
            p[5] = (m & 0x04u) ? fg : bg;
            p[6] = (m & 0x02u) ? fg : bg;
            p[7] = (m & 0x01u) ? fg : bg;
        }
    }
}

void surf_draw_gouraud_tri(fb::FbDev* dev, const SurfaceView& s,
                           int32_t x0, int32_t y0, uint32_t rgb0,
                           int32_t x1, int32_t y1, uint32_t rgb1,
                           int32_t x2, int32_t y2, uint32_t rgb2) {
    if (!s.pixels) return;
    if (s.is_vram && dev->hw_draw_gouraud_tri &&
        dev->hw_draw_gouraud_tri(dev, s.vram_off, s.stride,
                                 x0, y0, rgb0, x1, y1, rgb1, x2, y2, rgb2)) {
        return;
    }
    auto swap_v = [](int32_t& ax, int32_t& ay, uint32_t& ac,
                     int32_t& bx, int32_t& by, uint32_t& bc) {
        int32_t tx = ax; ax = bx; bx = tx;
        int32_t ty = ay; ay = by; by = ty;
        uint32_t tc = ac; ac = bc; bc = tc;
    };
    if (y0 > y1) swap_v(x0, y0, rgb0, x1, y1, rgb1);
    if (y1 > y2) swap_v(x1, y1, rgb1, x2, y2, rgb2);
    if (y0 > y1) swap_v(x0, y0, rgb0, x1, y1, rgb1);
    if (y2 == y0) return;

    const int64_t area = static_cast<int64_t>(x1 - x0) * (y2 - y0) -
                         static_cast<int64_t>(x2 - x0) * (y1 - y0);
    if (area == 0) return;

    const int32_t r0 = static_cast<int32_t>((rgb0 >> 16) & 0xFFu);
    const int32_t g0 = static_cast<int32_t>((rgb0 >> 8) & 0xFFu);
    const int32_t b0 = static_cast<int32_t>(rgb0 & 0xFFu);
    const int32_t r1 = static_cast<int32_t>((rgb1 >> 16) & 0xFFu);
    const int32_t g1 = static_cast<int32_t>((rgb1 >> 8) & 0xFFu);
    const int32_t b1 = static_cast<int32_t>(rgb1 & 0xFFu);
    const int32_t r2 = static_cast<int32_t>((rgb2 >> 16) & 0xFFu);
    const int32_t g2 = static_cast<int32_t>((rgb2 >> 8) & 0xFFu);
    const int32_t b2 = static_cast<int32_t>(rgb2 & 0xFFu);

    auto div_s64 = [](int64_t n, int64_t d) -> int32_t {
        if (d == 0) return 0;
        bool neg = false;
        uint64_t un = (n < 0) ? (neg = !neg, static_cast<uint64_t>(-n)) : static_cast<uint64_t>(n);
        uint64_t ud = (d < 0) ? (neg = !neg, static_cast<uint64_t>(-d)) : static_cast<uint64_t>(d);
        uint64_t q = 0, r = 0;
        for (int bit = 63; bit >= 0; --bit) {
            r = (r << 1) | ((un >> bit) & 1u);
            if (r >= ud) { r -= ud; q |= (1ULL << bit); }
        }
        return neg ? -static_cast<int32_t>(q) : static_cast<int32_t>(q);
    };
    auto grad_x = [&](int32_t c0, int32_t c1, int32_t c2) -> int32_t {
        const int64_t num = (static_cast<int64_t>(c1 - c0) * (y2 - y0) -
                             static_cast<int64_t>(c2 - c0) * (y1 - y0)) * 32768LL;
        return div_s64(num, area);
    };
    const int32_t dr_dx = grad_x(r0, r1, r2);
    const int32_t dg_dx = grad_x(g0, g1, g2);
    const int32_t db_dx = grad_x(b0, b1, b2);

    const int32_t max_w = static_cast<int32_t>(s.width);
    const int32_t max_h = static_cast<int32_t>(s.height);
    const int32_t y_start = (y0 < 0) ? 0 : y0;
    const int32_t y_end   = (y2 >= max_h) ? (max_h - 1) : y2;
    const int32_t dy02 = y2 - y0;

    auto clamp8 = [](int32_t v) -> uint32_t {
        const int32_t c = v >> 15;
        if (c < 0) return 0u;
        if (c > 255) return 255u;
        return static_cast<uint32_t>(c);
    };
    auto lerp_c15 = [](int32_t c0, int32_t c1, int32_t t, int32_t dy) -> int32_t {
        return (c0 << 15) + ((((c1 - c0) * t) * 2048) / dy) * 16;
    };

    for (int32_t y = y_start; y <= y_end; ++y) {
        const int32_t tA = y - y0;
        int32_t xA = x0 + ((x2 - x0) * tA) / dy02;
        int32_t rA = lerp_c15(r0, r2, tA, dy02);
        int32_t gA = lerp_c15(g0, g2, tA, dy02);
        int32_t bA = lerp_c15(b0, b2, tA, dy02);

        int32_t xB = 0, rB = 0, gB = 0, bB = 0;
        if (y < y1 && y1 > y0) {
            const int32_t dy01 = y1 - y0;
            const int32_t tB = y - y0;
            xB = x0 + ((x1 - x0) * tB) / dy01;
            rB = lerp_c15(r0, r1, tB, dy01);
            gB = lerp_c15(g0, g1, tB, dy01);
            bB = lerp_c15(b0, b1, tB, dy01);
        } else if (y2 > y1) {
            const int32_t dy12 = y2 - y1;
            const int32_t tB = y - y1;
            xB = x1 + ((x2 - x1) * tB) / dy12;
            rB = lerp_c15(r1, r2, tB, dy12);
            gB = lerp_c15(g1, g2, tB, dy12);
            bB = lerp_c15(b1, b2, tB, dy12);
        } else {
            xB = x1; rB = r1 << 15; gB = g1 << 15; bB = b1 << 15;
        }

        int32_t xL = xA, xR = xB, rL = rA, gL = gA, bL = bA;
        if (xA > xB) {
            xL = xB; xR = xA; rL = rB; gL = gB; bL = bB;
        }
        if (xL < 0) {
            rL += (-xL) * dr_dx;
            gL += (-xL) * dg_dx;
            bL += (-xL) * db_dx;
            xL = 0;
        }
        if (xR > max_w) xR = max_w;
        volatile uint32_t* line = s.pixels + static_cast<uint32_t>(y) * s.stride;
        for (int32_t x = xL; x < xR; ++x) {
            const uint32_t rgb = (clamp8(rL) << 16) | (clamp8(gL) << 8) | clamp8(bL);
            line[x] = abi::cpu_to_le32(rgb);
            rL += dr_dx;
            gL += dg_dx;
            bL += db_dx;
        }
    }
}

void surf_draw_tex_tri(fb::FbDev* dev, const SurfaceView& dst, const SurfaceView& tex,
                       int32_t x0, int32_t y0, uint32_t rgb0, int32_t u0, int32_t v0, int32_t q0,
                       int32_t x1, int32_t y1, uint32_t rgb1, int32_t u1, int32_t v1, int32_t q1,
                       int32_t x2, int32_t y2, uint32_t rgb2, int32_t u2, int32_t v2, int32_t q2) {
    if (!dst.pixels || !tex.pixels || tex.width == 0 || tex.height == 0) return;
    if (dst.is_vram && tex.is_vram && dev && dev->hw_draw_tex_tri) {
        if (dev->hw_draw_tex_tri(dev, dst.vram_off, dst.stride, tex.vram_off, tex.width, tex.height,
                                 x0, y0, rgb0, u0, v0, q0, x1, y1, rgb1, u1, v1, q1, x2, y2, rgb2, u2, v2, q2)) {
            return;
        }
    }

    struct Vtx { int32_t x, y; float r, g, b, s, t, q; };
    auto make_v = [](int32_t x, int32_t y, uint32_t rgb, int32_t u16, int32_t v16, int32_t q16) -> Vtx {
        const float q = (q16 > 0) ? (static_cast<float>(q16) / 65536.0f) : 1.0f;
        return Vtx{
            x, y,
            static_cast<float>((rgb >> 16) & 0xFFu),
            static_cast<float>((rgb >> 8) & 0xFFu),
            static_cast<float>(rgb & 0xFFu),
            (static_cast<float>(u16) / 65536.0f) * q,
            (static_cast<float>(v16) / 65536.0f) * q,
            q,
        };
    };
    Vtx p0 = make_v(x0, y0, rgb0, u0, v0, q0),
        p1 = make_v(x1, y1, rgb1, u1, v1, q1),
        p2 = make_v(x2, y2, rgb2, u2, v2, q2);
    auto swap_v = [](Vtx& a, Vtx& b) { Vtx tmp = a; a = b; b = tmp; };
    if (p0.y > p1.y) swap_v(p0, p1);
    if (p1.y > p2.y) swap_v(p1, p2);
    if (p0.y > p1.y) swap_v(p0, p1);
    if (p2.y == p0.y) return;

    const float dy02 = static_cast<float>(p2.y - p0.y), dy01 = static_cast<float>(p1.y - p0.y);
    const float area = static_cast<float>(p1.x - p0.x) * dy02 - static_cast<float>(p2.x - p0.x) * dy01;
    if (area > -0.5f && area < 0.5f) return;
    const float inv_area = 1.0f / area;

    auto grad_x = [&](float a0, float a1, float a2) -> float {
        return ((a1 - a0) * dy02 - (a2 - a0) * dy01) * inv_area;
    };
    const float dr_dx = grad_x(p0.r, p1.r, p2.r), dg_dx = grad_x(p0.g, p1.g, p2.g), db_dx = grad_x(p0.b, p1.b, p2.b);
    const float ds_dx = grad_x(p0.s, p1.s, p2.s), dt_dx = grad_x(p0.t, p1.t, p2.t), dq_dx = grad_x(p0.q, p1.q, p2.q);

    const int32_t max_w = static_cast<int32_t>(dst.width), max_h = static_cast<int32_t>(dst.height);
    const int32_t y_start = (p0.y < 0) ? 0 : p0.y, y_end = (p2.y >= max_h) ? (max_h - 1) : p2.y;
    const float inv_dy02 = 1.0f / dy02;
    const float inv_dy01 = (p1.y > p0.y) ? (1.0f / dy01) : 0.0f;
    const float inv_dy12 = (p2.y > p1.y) ? (1.0f / static_cast<float>(p2.y - p1.y)) : 0.0f;
    const float twf = static_cast<float>(tex.width), thf = static_cast<float>(tex.height);
    const uint32_t tw_mask = tex.width - 1u, th_mask = tex.height - 1u;
    const bool pow2 = ((tex.width & tw_mask) == 0u) && ((tex.height & th_mask) == 0u);

    for (int32_t y = y_start; y <= y_end; ++y) {
        const float fA = static_cast<float>(y - p0.y) * inv_dy02;
        int32_t xA = p0.x + static_cast<int32_t>(static_cast<float>(p2.x - p0.x) * fA);
        float rA = p0.r + (p2.r - p0.r) * fA, gA = p0.g + (p2.g - p0.g) * fA, bA = p0.b + (p2.b - p0.b) * fA;
        float sA = p0.s + (p2.s - p0.s) * fA, tA = p0.t + (p2.t - p0.t) * fA, qA = p0.q + (p2.q - p0.q) * fA;

        int32_t xB = p1.x;
        float rB = p1.r, gB = p1.g, bB = p1.b, sB = p1.s, tB = p1.t, qB = p1.q;
        if (y < p1.y && p1.y > p0.y) {
            const float fB = static_cast<float>(y - p0.y) * inv_dy01;
            xB = p0.x + static_cast<int32_t>(static_cast<float>(p1.x - p0.x) * fB);
            rB = p0.r + (p1.r - p0.r) * fB; gB = p0.g + (p1.g - p0.g) * fB; bB = p0.b + (p1.b - p0.b) * fB;
            sB = p0.s + (p1.s - p0.s) * fB; tB = p0.t + (p1.t - p0.t) * fB; qB = p0.q + (p1.q - p0.q) * fB;
        } else if (p2.y > p1.y) {
            const float fB = static_cast<float>(y - p1.y) * inv_dy12;
            xB = p1.x + static_cast<int32_t>(static_cast<float>(p2.x - p1.x) * fB);
            rB = p1.r + (p2.r - p1.r) * fB; gB = p1.g + (p2.g - p1.g) * fB; bB = p1.b + (p2.b - p1.b) * fB;
            sB = p1.s + (p2.s - p1.s) * fB; tB = p1.t + (p2.t - p1.t) * fB; qB = p1.q + (p2.q - p1.q) * fB;
        }

        int32_t xL = xA, xR = xB;
        float rL = rA, gL = gA, bL = bA, sL = sA, tL = tA, qL = qA;
        if (xA > xB) {
            xL = xB; xR = xA; rL = rB; gL = gB; bL = bB; sL = sB; tL = tB; qL = qB;
        }
        if (xL < 0) {
            const float skip = static_cast<float>(-xL);
            rL += skip * dr_dx; gL += skip * dg_dx; bL += skip * db_dx;
            sL += skip * ds_dx; tL += skip * dt_dx; qL += skip * dq_dx;
            xL = 0;
        }
        if (xR > max_w) xR = max_w;
        volatile uint32_t* line = dst.pixels + static_cast<uint32_t>(y) * dst.stride;
        for (int32_t x = xL; x < xR; ++x) {
            const float inv_q = (qL > 1e-6f) ? (1.0f / qL) : 1.0f;
            int32_t iu = static_cast<int32_t>(sL * inv_q * twf);
            int32_t iv = static_cast<int32_t>(tL * inv_q * thf);
            uint32_t tx = pow2 ? (static_cast<uint32_t>(iu) & tw_mask)
                               : static_cast<uint32_t>(iu < 0 ? 0 : (iu >= static_cast<int32_t>(tex.width) ? static_cast<int32_t>(tex.width - 1u) : iu));
            uint32_t ty = pow2 ? (static_cast<uint32_t>(iv) & th_mask)
                               : static_cast<uint32_t>(iv < 0 ? 0 : (iv >= static_cast<int32_t>(tex.height) ? static_cast<int32_t>(tex.height - 1u) : iv));
            const uint32_t texel = abi::le32_to_cpu(tex.pixels[ty * tex.stride + tx]);
            const uint32_t tr = (texel >> 16) & 0xFFu, tg = (texel >> 8) & 0xFFu, tb = texel & 0xFFu;
            const uint32_t dr = (rL <= 0.0f) ? 0u : ((rL >= 255.0f) ? 255u : static_cast<uint32_t>(rL));
            const uint32_t dg = (gL <= 0.0f) ? 0u : ((gL >= 255.0f) ? 255u : static_cast<uint32_t>(gL));
            const uint32_t db = (bL <= 0.0f) ? 0u : ((bL >= 255.0f) ? 255u : static_cast<uint32_t>(bL));
            const uint32_t out_rgb = (((tr * dr) >> 8) << 16) | (((tg * dg) >> 8) << 8) | ((tb * db) >> 8);
            line[x] = abi::cpu_to_le32(out_rgb);
            rL += dr_dx; gL += dg_dx; bL += db_dx;
            sL += ds_dx; tL += dt_dx; qL += dq_dx;
        }
    }
}

int32_t exec_drm_cs(fb::FbDev* dev, const uint8_t* cs, size_t cs_bytes) {
    if (!dev || !cs || cs_bytes < 4u) return abi::kErrInval;
    size_t off = 0;
    while (off + 4u <= cs_bytes) {
        const uint32_t hdr = abi::rd_le32(cs + off);
        const abi::GpuCmdOp op = abi::gpu_cmd_op(hdr);
        const uint16_t words = abi::gpu_cmd_words(hdr);
        if (words == 0 || off + static_cast<size_t>(words) * 4u > cs_bytes) {
            return abi::kErrInval;
        }
        auto arg = [&](uint16_t idx) -> uint32_t {
            return abi::rd_le32(cs + off + static_cast<size_t>(idx) * 4u);
        };
        if (op == abi::GpuCmdOp::kNop) {
            // No-op
        } else if (op == abi::GpuCmdOp::kFillRect && words >= 7u) {
            SurfaceView dst{};
            if (resolve_surface(dev, arg(1), &dst)) {
                surf_fill_rect(dev, dst, arg(2), arg(3), arg(4), arg(5), arg(6));
            }
        } else if (op == abi::GpuCmdOp::kBlit2d && words >= 9u) {
            SurfaceView dst{}, src{};
            if (resolve_surface(dev, arg(1), &dst) && resolve_surface(dev, arg(2), &src)) {
                surf_blit_2d(dev, dst, src, arg(3), arg(4), arg(5), arg(6), arg(7), arg(8));
            }
        } else if (op == abi::GpuCmdOp::kBlitMono1bpp && words >= 8u) {
            SurfaceView dst{};
            const size_t bits_off = off + 8u * 4u;
            const size_t bits_len = static_cast<size_t>(words - 8u) * 4u;
            if (resolve_surface(dev, arg(1), &dst)) {
                surf_blit_mono1bpp(dev, dst, arg(2), arg(3), arg(4), arg(5),
                                   arg(6), arg(7), cs + bits_off, bits_len);
            }
        } else if (op == abi::GpuCmdOp::kPresent && words >= 6u) {
            SurfaceView dst{}, src{};
            if (resolve_surface(dev, abi::kDrmHandleScanout, &dst) &&
                resolve_surface(dev, arg(1), &src)) {
                if (src.is_vram && dev->hw_set_scanout) {
                    dev->hw_set_scanout(dev, src.vram_off);
                } else if (src.pixels != dst.pixels) {
                    const uint32_t w = arg(4) ? arg(4) : src.width;
                    const uint32_t h = arg(5) ? arg(5) : src.height;
                    surf_blit_2d(dev, dst, src, arg(2), arg(3), arg(2), arg(3), w, h);
                }
            }
        } else if (op == abi::GpuCmdOp::k3dClear && words >= 3u) {
            SurfaceView dst{};
            if (resolve_surface(dev, arg(1), &dst)) {
                surf_fill_rect(dev, dst, 0u, 0u, dst.width, dst.height, arg(2));
            }
        } else if (op == abi::GpuCmdOp::k3dDrawTris && words >= 3u) {
            SurfaceView dst{};
            const uint32_t tri_cnt = arg(2);
            if (3u + tri_cnt * 9u <= words && resolve_surface(dev, arg(1), &dst)) {
                for (uint32_t ti = 0; ti < tri_cnt; ++ti) {
                    const uint16_t b = static_cast<uint16_t>(3u + ti * 9u);
                    surf_draw_gouraud_tri(dev, dst,
                                          static_cast<int32_t>(arg(b + 0)), static_cast<int32_t>(arg(b + 1)), arg(b + 2),
                                          static_cast<int32_t>(arg(b + 3)), static_cast<int32_t>(arg(b + 4)), arg(b + 5),
                                          static_cast<int32_t>(arg(b + 6)), static_cast<int32_t>(arg(b + 7)), arg(b + 8));
                }
            }
        } else if (op == abi::GpuCmdOp::kTexUpload && words >= 6u) {
            SurfaceView tex{};
            const uint32_t x = arg(2), y = arg(3), w = arg(4), h = arg(5);
            if (w > 0 && h > 0 && static_cast<uint64_t>(w) * h <= words - 6u &&
                resolve_surface(dev, arg(1), &tex) && tex.pixels &&
                x + w <= tex.width && y + h <= tex.height) {
                for (uint32_t row = 0; row < h; ++row) {
                    volatile uint32_t* dst_row = tex.pixels + (y + row) * tex.stride + x;
                    for (uint32_t col = 0; col < w; ++col) {
                        const uint32_t px = arg(static_cast<uint16_t>(6u + row * w + col));
                        dst_row[col] = abi::cpu_to_le32(px);
                    }
                }
            }
        } else if (op == abi::GpuCmdOp::k3dDrawTexTris && words >= 4u) {
            SurfaceView dst{}, tex{};
            const uint32_t tri_cnt = arg(3);
            if (4u + tri_cnt * 18u <= words &&
                resolve_surface(dev, arg(1), &dst) &&
                resolve_surface(dev, arg(2), &tex)) {
                for (uint32_t ti = 0; ti < tri_cnt; ++ti) {
                    const uint16_t b = static_cast<uint16_t>(4u + ti * 18u);
                    surf_draw_tex_tri(dev, dst, tex,
                                      static_cast<int32_t>(arg(b + 0)),  static_cast<int32_t>(arg(b + 1)),  arg(b + 2),
                                      static_cast<int32_t>(arg(b + 3)),  static_cast<int32_t>(arg(b + 4)),  static_cast<int32_t>(arg(b + 5)),
                                      static_cast<int32_t>(arg(b + 6)),  static_cast<int32_t>(arg(b + 7)),  arg(b + 8),
                                      static_cast<int32_t>(arg(b + 9)),  static_cast<int32_t>(arg(b + 10)), static_cast<int32_t>(arg(b + 11)),
                                      static_cast<int32_t>(arg(b + 12)), static_cast<int32_t>(arg(b + 13)), arg(b + 14),
                                      static_cast<int32_t>(arg(b + 15)), static_cast<int32_t>(arg(b + 16)), static_cast<int32_t>(arg(b + 17)));
                }
            }
        }
        off += static_cast<size_t>(words) * 4u;
    }
    return 0;
}

void handle_drm_req(abi::IoRing& ring, fb::FbDev* dev, const char* buf, size_t len) {
    abi::DrmResp resp{};
    resp.status = abi::kErrInval;
    if (!dev || !buf || len < sizeof(abi::DrmReq)) {
        g_last_drm_resp = resp;
        return;
    }
    abi::DrmReq req{};
    auto* dst_b = reinterpret_cast<uint8_t*>(&req);
    for (size_t i = 0; i < sizeof(req); ++i) dst_b[i] = static_cast<uint8_t>(buf[i]);

    resp.op = req.op;
    resp.width = dev->width;
    resp.height = dev->height;
    resp.pitch = dev->pitch;
    resp.bpp = dev->bpp;
    resp.caps = abi::kDrmCapDumbBuffer | abi::kDrmCapVramBo | abi::kDrmCapPageFlip | abi::kDrmCap2dAccel |
                (dev->hw_3d_accel ? abi::kDrmCap3dAccel : 0u);
    const char* dname = dev->name ? dev->name : "none";
    for (size_t i = 0; i < sizeof(resp.driver) - 1 && dname[i] != '\0'; ++i) resp.driver[i] = dname[i];

    const size_t vram_total = dev->vram_bytes ? dev->vram_bytes : dev->fb_bytes;
    const auto op = static_cast<abi::DrmOp>(req.op);
    if (op == abi::DrmOp::kGetResources) {
        resp.status = 0;
        resp.handle = g_active_crtc_handle;
        resp.size = static_cast<uint32_t>(vram_total);
        resp.fence_seq = g_drm_fence_seq;
    } else if (op == abi::DrmOp::kGemCreate) {
        const uint32_t w = req.width ? req.width : dev->width;
        const uint32_t h = req.height ? req.height : dev->height;
        const uint32_t bpp = req.bpp ? req.bpp : 32u;
        const uint32_t pitch = (w == dev->width) ? dev->pitch : (w * (bpp / 8u));
        const uint32_t bytes = pitch * h;
        size_t slot = kMaxGemBos;
        for (size_t i = 0; i < kMaxGemBos; ++i) {
            if (!g_gem_bos[i].used) { slot = i; break; }
        }
        if (slot == kMaxGemBos || bytes == 0) {
            resp.status = abi::kErrNoMem;
        } else if ((req.flags & abi::kGemFlagVram) != 0u || (req.flags & abi::kGemFlagScanout) != 0u) {
            uint32_t voff = 0u;
            if ((req.flags & abi::kGemFlagScanout) != 0u && g_vram_next_off == 0u) {
                voff = 0u;
            } else {
                const uint32_t min_off = static_cast<uint32_t>((dev->fb_bytes + 4095u) & ~4095u);
                voff = (g_vram_next_off > min_off) ? g_vram_next_off : min_off;
            }
            const uint32_t aligned_sz = (bytes + 4095u) & ~4095u;
            if (!dev->pixels || static_cast<size_t>(voff) + bytes > vram_total) {
                // Fallback for devices without offscreen VRAM (e.g. bochs-vbe / boot-fb):
                // back non-scanout texture/offscreen BOs with anonymous kMap RAM pages.
                if ((req.flags & abi::kGemFlagScanout) == 0u && aligned_sz <= 256u * 1024u) {
                    uint64_t va = 0;
                    abi::Sqe mp = usr::make_sqe(abi::OpCode::kMap, 0, 0, aligned_sz,
                                                abi::kProtRead | abi::kProtWrite, 202);
                    mp.aux[0] = reinterpret_cast<uintptr_t>(&va);
                    if (usr::ring_call(ring, mp) == 0 && va != 0) {
                        GemBo& bo = g_gem_bos[slot];
                        bo = GemBo{};
                        bo.used = true;
                        bo.handle = g_next_gem_handle++;
                        bo.flags = req.flags & ~abi::kGemFlagVram;
                        bo.width = w;
                        bo.height = h;
                        bo.pitch = pitch;
                        bo.bpp = bpp;
                        bo.size = bytes;
                        bo.is_kmap = true;
                        bo.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(va));
                        resp.status = 0;
                        resp.handle = bo.handle;
                        resp.width = bo.width;
                        resp.height = bo.height;
                        resp.pitch = bo.pitch;
                        resp.bpp = bo.bpp;
                        resp.size = bo.size;
                    } else {
                        resp.status = abi::kErrNoMem;
                    }
                } else {
                    resp.status = abi::kErrNoMem;
                }
            } else {
                if (voff + aligned_sz > g_vram_next_off) g_vram_next_off = voff + aligned_sz;
                GemBo& bo = g_gem_bos[slot];
                bo = GemBo{};
                bo.used = true;
                bo.handle = g_next_gem_handle++;
                bo.flags = req.flags;
                bo.width = w;
                bo.height = h;
                bo.pitch = pitch;
                bo.bpp = bpp;
                bo.size = bytes;
                bo.vram_off = voff;
                bo.pixels = dev->pixels + (voff / 4u);
                resp.status = 0;
                resp.handle = bo.handle;
                resp.width = bo.width;
                resp.height = bo.height;
                resp.pitch = bo.pitch;
                resp.bpp = bo.bpp;
                resp.size = bo.size;
                resp.vram_off = bo.vram_off;
            }
        } else {
            // SHM-backed zero-copy CPU-mappable GEM BO (up to 4096 bytes per BO page).
            if (bytes > 4096u) {
                resp.status = abi::kErrNoMem;
            } else {
                const int32_t sid = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 4096, 0, 201));
                char* va = (sid > 0) ? map_client_shm(ring, static_cast<uint32_t>(sid)) : nullptr;
                if (!va) {
                    resp.status = abi::kErrNoMem;
                } else {
                    for (size_t i = 0; i < 4096u; ++i) va[i] = 0;
                    GemBo& bo = g_gem_bos[slot];
                    bo = GemBo{};
                    bo.used = true;
                    bo.handle = g_next_gem_handle++;
                    bo.flags = req.flags | abi::kGemFlagShm;
                    bo.width = w;
                    bo.height = h;
                    bo.pitch = pitch;
                    bo.bpp = bpp;
                    bo.size = bytes;
                    bo.shm_id = static_cast<uint32_t>(sid);
                    bo.pixels = reinterpret_cast<volatile uint32_t*>(va);
                    resp.status = 0;
                    resp.handle = bo.handle;
                    resp.width = bo.width;
                    resp.height = bo.height;
                    resp.pitch = bo.pitch;
                    resp.bpp = bo.bpp;
                    resp.size = bo.size;
                    resp.shm_id = bo.shm_id;
                }
            }
        }
    } else if (op == abi::DrmOp::kGemClose) {
        resp.status = abi::kErrNoEnt;
        for (size_t i = 0; i < kMaxGemBos; ++i) {
            if (g_gem_bos[i].used && g_gem_bos[i].handle == req.handle) {
                if (g_active_crtc_handle == req.handle) g_active_crtc_handle = abi::kDrmHandleScanout;
                if (g_gem_bos[i].is_kmap && g_gem_bos[i].pixels) {
                    const uint32_t unmap_sz = (g_gem_bos[i].size + 4095u) & ~4095u;
                    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kUnmap, 0,
                                                       reinterpret_cast<uintptr_t>(g_gem_bos[i].pixels),
                                                       unmap_sz, 0, 203));
                }
                g_gem_bos[i] = GemBo{};
                uint32_t max_end = 0u;
                for (size_t j = 0; j < kMaxGemBos; ++j) {
                    if (g_gem_bos[j].used &&
                        (g_gem_bos[j].flags & (abi::kGemFlagVram | abi::kGemFlagScanout)) != 0u) {
                        const uint32_t end = g_gem_bos[j].vram_off + ((g_gem_bos[j].size + 4095u) & ~4095u);
                        if (end > max_end) max_end = end;
                    }
                }
                g_vram_next_off = max_end;
                resp.status = 0;
                break;
            }
        }
    } else if (op == abi::DrmOp::kModeSetCrtc) {
        if (req.width != 0 && req.height != 0 &&
            (req.width != dev->width || req.height != dev->height) && dev->hw_set_mode) {
            if (!dev->hw_set_mode(dev, req.width, req.height, req.bpp ? req.bpp : 32u)) {
                resp.status = abi::kErrInval;
                g_last_drm_resp = resp;
                return;
            }
            resp.width = dev->width;
            resp.height = dev->height;
            resp.pitch = dev->pitch;
            resp.bpp = dev->bpp;
        }
        SurfaceView s{};
        if (resolve_surface(dev, req.handle, &s)) {
            g_active_crtc_handle = req.handle;
            if (s.is_vram && dev->hw_set_scanout) {
                dev->hw_set_scanout(dev, s.vram_off);
            }
            ++g_drm_fence_seq;
            resp.status = 0;
            resp.handle = g_active_crtc_handle;
            resp.fence_seq = g_drm_fence_seq;
        } else {
            resp.status = abi::kErrNoEnt;
        }
    } else if (op == abi::DrmOp::kPageFlip) {
        SurfaceView dst{}, src{};
        if (resolve_surface(dev, abi::kDrmHandleScanout, &dst) &&
            resolve_surface(dev, req.handle, &src)) {
            if (src.is_vram && dev->hw_set_scanout) {
                dev->hw_set_scanout(dev, src.vram_off);
            } else if (src.pixels != dst.pixels) {
                const uint32_t w = req.width ? req.width : src.width;
                const uint32_t h = req.height ? req.height : src.height;
                surf_blit_2d(dev, dst, src, req.x, req.y, 0, 0, w, h);
            }
            ++g_drm_fence_seq;
            resp.status = 0;
            resp.handle = req.handle;
            resp.fence_seq = g_drm_fence_seq;
        } else {
            resp.status = abi::kErrNoEnt;
        }
    } else if (op == abi::DrmOp::kCsSubmit) {
        const uint8_t* cs_ptr = nullptr;
        size_t cs_len = req.cs_bytes;
        if (req.cs_shm_id != 0) {
            char* cshm = map_client_shm(ring, req.cs_shm_id);
            if (cshm && req.cs_shm_off + cs_len <= 4096u) {
                cs_ptr = reinterpret_cast<const uint8_t*>(cshm + req.cs_shm_off);
            }
        } else if (sizeof(abi::DrmReq) + cs_len <= len) {
            cs_ptr = reinterpret_cast<const uint8_t*>(buf + sizeof(abi::DrmReq));
        }
        resp.status = exec_drm_cs(dev, cs_ptr, cs_len);
        if (resp.status == 0) {
            ++g_drm_fence_seq;
            resp.fence_seq = g_drm_fence_seq;
        }
    }
    g_last_drm_resp = resp;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    fb::FbDev* dev = fb::probe_fb(ring);

    static constexpr char kCtlPath[]  = "/dev/fb0/ctl";
    static constexpr char kDataPath[] = "/dev/fb0/data";
    static constexpr char kDrmPath[]  = "/dev/dri/card0";

    // Register ctl first so control writes drain ahead of data reads in kIpcRecvAny.
    const int32_t ep_ctl = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kCtlPath), sizeof(kCtlPath) - 1, 0, 100));
    const int32_t ep_data = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kDataPath), sizeof(kDataPath) - 1, 0, 101));
    const int32_t ep_drm = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kDrmPath), sizeof(kDrmPath) - 1, 0, 102));

    abi::IpcMsg msg{};
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(
            abi::OpCode::kIpcRecv, abi::kIpcRecvAny,
            reinterpret_cast<uintptr_t>(&msg), sizeof(msg), 0, 104));
        if (r <= 0) continue;

        const int32_t ep = static_cast<int32_t>(msg.reserved);
        int32_t reply_code = 0;
        char* shm = (msg.shm_id != 0) ? map_client_shm(ring, msg.shm_id) : nullptr;
        char* buf = shm ? (shm + msg.shm_offset) : msg.data;

        if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            if (ep == ep_ctl && buf) {
                char out[128]{};
                size_t p = 0;
                if (dev) {
                    p = usr::append_uint(out, p, dev->width);
                    out[p++] = 'x';
                    p = usr::append_uint(out, p, dev->height);
                    out[p++] = 'x';
                    p = usr::append_uint(out, p, dev->bpp);
                    p = usr::append_str(out, p, " pitch=");
                    p = usr::append_uint(out, p, dev->pitch);
                    p = usr::append_str(out, p, " fmt=xrgb8888 drv=");
                    p = usr::append_str(out, p, dev->name ? dev->name : "none");
                    p = usr::append_str(out, p, " hw=");
                    p = usr::append_uint(out, p, dev->hw_present ? 1u : 0u);
                } else {
                    p = usr::append_str(out, p, "NO-FB");
                }
                const size_t n = (p < msg.len) ? p : msg.len;
                for (size_t i = 0; i < n; ++i) buf[i] = out[i];
                if (n < msg.len) buf[n] = '\0';
                reply_code = static_cast<int32_t>(n);
            } else if (ep == ep_drm && buf) {
                const size_t n = (sizeof(g_last_drm_resp) < msg.len) ? sizeof(g_last_drm_resp) : msg.len;
                const auto* src = reinterpret_cast<const uint8_t*>(&g_last_drm_resp);
                for (size_t i = 0; i < n; ++i) buf[i] = static_cast<char>(src[i]);
                reply_code = static_cast<int32_t>(n);
            } else if (ep == ep_data && buf && dev && dev->pixels) {
                const size_t off = static_cast<size_t>(msg.file_offset);
                if (off < dev->fb_bytes) {
                    size_t n = msg.len;
                    if (n > dev->fb_bytes - off) n = dev->fb_bytes - off;
                    const auto* src = reinterpret_cast<const volatile uint8_t*>(dev->pixels) + off;
                    for (size_t i = 0; i < n; ++i) buf[i] = static_cast<char>(src[i]);
                    reply_code = static_cast<int32_t>(n);
                }
            }
        } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite)) {
            if (ep == ep_ctl && buf && msg.len > 0 && dev) {
                if (starts_with(buf, msg.len, "clear ")) {
                    size_t pos = 6;
                    const uint32_t rgb = parse_hex32(buf, msg.len, &pos);
                    fb_fill_rect(dev, 0, 0, dev->width, dev->height, rgb);
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "rect ")) {
                    size_t pos = 5;
                    const uint32_t x = parse_dec(buf, msg.len, &pos);
                    const uint32_t y = parse_dec(buf, msg.len, &pos);
                    const uint32_t w = parse_dec(buf, msg.len, &pos);
                    const uint32_t h = parse_dec(buf, msg.len, &pos);
                    const uint32_t rgb = parse_hex32(buf, msg.len, &pos);
                    fb_fill_rect(dev, x, y, w, h, rgb);
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "pixel ")) {
                    size_t pos = 6;
                    const uint32_t x = parse_dec(buf, msg.len, &pos);
                    const uint32_t y = parse_dec(buf, msg.len, &pos);
                    const uint32_t rgb = parse_hex32(buf, msg.len, &pos);
                    fb_fill_rect(dev, x, y, 1, 1, rgb);
                    reply_code = static_cast<int32_t>(msg.len);
                } else if (starts_with(buf, msg.len, "scroll ")) {
                    size_t pos = 7;
                    const uint32_t dy = parse_dec(buf, msg.len, &pos);
                    const uint32_t rgb = parse_hex32(buf, msg.len, &pos);
                    fb_scroll_up(dev, dy, rgb);
                    reply_code = static_cast<int32_t>(msg.len);
                } else {
                    reply_code = abi::kErrInval;
                }
            } else if (ep == ep_drm && buf) {
                handle_drm_req(ring, dev, buf, msg.len);
                reply_code = (g_last_drm_resp.status == 0) ? static_cast<int32_t>(msg.len) : g_last_drm_resp.status;
            } else if (ep == ep_data && buf && dev && dev->pixels) {
                const size_t off = static_cast<size_t>(msg.file_offset);
                if (off < dev->fb_bytes) {
                    size_t n = msg.len;
                    if (n > dev->fb_bytes - off) n = dev->fb_bytes - off;
                    if ((off & 3u) == 0u && (n & 3u) == 0u) {
                        auto* dst32 = dev->pixels + (off / 4u);
                        const auto* src8 = reinterpret_cast<const uint8_t*>(buf);
                        const size_t words = n / 4u;
                        for (size_t i = 0; i < words; ++i) {
                            dst32[i] = abi::cpu_to_le32(abi::rd_le32(src8 + i * 4u));
                        }
                    } else {
                        auto* dst = reinterpret_cast<volatile uint8_t*>(dev->pixels) + off;
                        for (size_t i = 0; i < n; ++i) dst[i] = static_cast<uint8_t>(buf[i]);
                    }
                    reply_code = static_cast<int32_t>(n);
                }
            } else {
                reply_code = abi::kErrInval;
            }
        }

        usr::ring_call(ring, usr::make_sqe(
            abi::OpCode::kIpcReply, msg.req_id, 0, 0, static_cast<uint32_t>(reply_code), 105));
    }
}
