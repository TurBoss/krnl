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
uint32_t g_zbuf_handle = 0;
uint32_t g_3d_state_flags = 0;
abi::DrmResp g_last_drm_resp{};

struct SurfaceView {
    volatile uint32_t* pixels = nullptr;
    uint32_t width    = 0;
    uint32_t height   = 0;
    uint32_t stride   = 0; // pixels per row
    uint32_t bpp      = 32;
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
        out->bpp      = 32u;
        out->vram_off = 0u;
        out->is_vram  = dev->hw_present;
        return true;
    }
    for (size_t i = 0; i < kMaxGemBos; ++i) {
        if (g_gem_bos[i].used && g_gem_bos[i].handle == handle && g_gem_bos[i].pixels) {
            const uint32_t bps = (g_gem_bos[i].bpp >= 8u) ? (g_gem_bos[i].bpp / 8u) : 4u;
            out->pixels   = g_gem_bos[i].pixels;
            out->width    = g_gem_bos[i].width;
            out->height   = g_gem_bos[i].height;
            out->stride   = (g_gem_bos[i].pitch >= g_gem_bos[i].width * bps)
                                ? (g_gem_bos[i].pitch / bps) : g_gem_bos[i].width;
            out->bpp      = g_gem_bos[i].bpp;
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

void surf_clear_z16(fb::FbDev* dev, const SurfaceView& zbuf, uint16_t z16) {
    if (!zbuf.pixels || zbuf.bpp != 16u || zbuf.width == 0 || zbuf.height == 0) return;
    if (zbuf.is_vram && dev && dev->hw_clear_z16 &&
        dev->hw_clear_z16(dev, zbuf.vram_off, zbuf.stride, zbuf.width, zbuf.height, z16)) {
        return;
    }
    const uint32_t zrep = abi::cpu_to_le32((static_cast<uint32_t>(z16) << 16) | z16);
    const uint32_t w2 = zbuf.width / 2u;
    for (uint32_t row = 0; row < zbuf.height; ++row) {
        volatile uint32_t* line32 = reinterpret_cast<volatile uint32_t*>(
            reinterpret_cast<volatile uint16_t*>(zbuf.pixels) + row * zbuf.stride);
        for (uint32_t col = 0; col < w2; ++col) line32[col] = zrep;
    }
}

void surf_draw_gouraud_tri(fb::FbDev* dev, const SurfaceView& s, const SurfaceView* zbuf, bool z_write,
                           int32_t x0, int32_t y0, int32_t z0, uint32_t rgb0,
                           int32_t x1, int32_t y1, int32_t z1, uint32_t rgb1,
                           int32_t x2, int32_t y2, int32_t z2, uint32_t rgb2) {
    if (!s.pixels) return;
    const bool use_z = (zbuf && zbuf->pixels && zbuf->bpp == 16u &&
                        zbuf->width == s.width && zbuf->height == s.height);
    if (s.is_vram && (!use_z || zbuf->is_vram) && dev->hw_draw_gouraud_tri &&
        dev->hw_draw_gouraud_tri(dev, s.vram_off, s.stride,
                                 use_z ? zbuf->vram_off : 0xFFFFFFFFu, z_write,
                                 x0, y0, z0, rgb0, x1, y1, z1, rgb1, x2, y2, z2, rgb2)) {
        return;
    }
    auto swap_v = [](int32_t& ax, int32_t& ay, int32_t& az, uint32_t& ac,
                     int32_t& bx, int32_t& by, int32_t& bz, uint32_t& bc) {
        int32_t tx = ax; ax = bx; bx = tx;
        int32_t ty = ay; ay = by; by = ty;
        int32_t tz = az; az = bz; bz = tz;
        uint32_t tc = ac; ac = bc; bc = tc;
    };
    if (y0 > y1) swap_v(x0, y0, z0, rgb0, x1, y1, z1, rgb1);
    if (y1 > y2) swap_v(x1, y1, z1, rgb1, x2, y2, z2, rgb2);
    if (y0 > y1) swap_v(x0, y0, z0, rgb0, x1, y1, z1, rgb1);
    if (y2 == y0) return;

    const float dy02 = static_cast<float>(y2 - y0), dy01 = static_cast<float>(y1 - y0);
    const float area = static_cast<float>(x1 - x0) * dy02 - static_cast<float>(x2 - x0) * dy01;
    if (area > -0.5f && area < 0.5f) return;
    const float inv_area = 1.0f / area;

    const float r0 = static_cast<float>((rgb0 >> 16) & 0xFFu), g0 = static_cast<float>((rgb0 >> 8) & 0xFFu), b0 = static_cast<float>(rgb0 & 0xFFu);
    const float r1 = static_cast<float>((rgb1 >> 16) & 0xFFu), g1 = static_cast<float>((rgb1 >> 8) & 0xFFu), b1 = static_cast<float>(rgb1 & 0xFFu);
    const float r2 = static_cast<float>((rgb2 >> 16) & 0xFFu), g2 = static_cast<float>((rgb2 >> 8) & 0xFFu), b2 = static_cast<float>(rgb2 & 0xFFu);
    const float fz0 = static_cast<float>(z0), fz1 = static_cast<float>(z1), fz2 = static_cast<float>(z2);
    auto grad_x = [&](float a0, float a1, float a2) -> float { return ((a1 - a0) * dy02 - (a2 - a0) * dy01) * inv_area; };
    const float dr_dx = grad_x(r0, r1, r2), dg_dx = grad_x(g0, g1, g2), db_dx = grad_x(b0, b1, b2), dz_dx = grad_x(fz0, fz1, fz2);

    const int32_t max_w = static_cast<int32_t>(s.width), max_h = static_cast<int32_t>(s.height);
    const int32_t y_start = (y0 < 0) ? 0 : y0, y_end = (y2 >= max_h) ? (max_h - 1) : y2;
    const float inv_dy02 = 1.0f / dy02;
    const float inv_dy01 = (y1 > y0) ? (1.0f / dy01) : 0.0f;
    const float inv_dy12 = (y2 > y1) ? (1.0f / static_cast<float>(y2 - y1)) : 0.0f;
    auto clamp8 = [](float v) -> uint32_t {
        if (v <= 0.0f) return 0u;
        if (v >= 255.0f) return 255u;
        return static_cast<uint32_t>(v);
    };

    for (int32_t y = y_start; y <= y_end; ++y) {
        const float fA = static_cast<float>(y - y0) * inv_dy02;
        int32_t xA = x0 + static_cast<int32_t>(static_cast<float>(x2 - x0) * fA);
        float rA = r0 + (r2 - r0) * fA, gA = g0 + (g2 - g0) * fA, bA = b0 + (b2 - b0) * fA, zA = fz0 + (fz2 - fz0) * fA;

        int32_t xB = x1;
        float rB = r1, gB = g1, bB = b1, zB = fz1;
        if (y < y1 && y1 > y0) {
            const float fB = static_cast<float>(y - y0) * inv_dy01;
            xB = x0 + static_cast<int32_t>(static_cast<float>(x1 - x0) * fB);
            rB = r0 + (r1 - r0) * fB; gB = g0 + (g1 - g0) * fB; bB = b0 + (b1 - b0) * fB; zB = fz0 + (fz1 - fz0) * fB;
        } else if (y2 > y1) {
            const float fB = static_cast<float>(y - y1) * inv_dy12;
            xB = x1 + static_cast<int32_t>(static_cast<float>(x2 - x1) * fB);
            rB = r1 + (r2 - r1) * fB; gB = g1 + (g2 - g1) * fB; bB = b1 + (b2 - b1) * fB; zB = fz1 + (fz2 - fz1) * fB;
        }

        int32_t xL = xA, xR = xB;
        float rL = rA, gL = gA, bL = bA, zL = zA;
        if (xA > xB) { xL = xB; xR = xA; rL = rB; gL = gB; bL = bB; zL = zB; }
        if (xL < 0) {
            const float skip = static_cast<float>(-xL);
            rL += skip * dr_dx; gL += skip * dg_dx; bL += skip * db_dx; zL += skip * dz_dx;
            xL = 0;
        }
        if (xR > max_w) xR = max_w;
        volatile uint32_t* line = s.pixels + static_cast<uint32_t>(y) * s.stride;
        volatile uint16_t* zline = use_z ? (reinterpret_cast<volatile uint16_t*>(zbuf->pixels) + static_cast<uint32_t>(y) * zbuf->stride) : nullptr;
        for (int32_t x = xL; x < xR; ++x) {
            bool pass = true;
            uint16_t zv = 0;
            if (zline) {
                zv = (zL <= 0.0f) ? 0u : ((zL >= 65535.0f) ? 65535u : static_cast<uint16_t>(zL));
                pass = (zv < abi::le16_to_cpu(zline[x]));
            }
            if (pass) {
                const uint32_t rgb = (clamp8(rL) << 16) | (clamp8(gL) << 8) | clamp8(bL);
                line[x] = abi::cpu_to_le32(rgb);
                if (zline && z_write) zline[x] = abi::cpu_to_le16(zv);
            }
            rL += dr_dx; gL += dg_dx; bL += db_dx; zL += dz_dx;
        }
    }
}

void surf_draw_tex_tri(fb::FbDev* dev, const SurfaceView& dst, const SurfaceView& tex, const SurfaceView* zbuf, bool z_write,
                       int32_t x0, int32_t y0, int32_t z0, uint32_t rgb0, int32_t u0, int32_t v0, int32_t q0,
                       int32_t x1, int32_t y1, int32_t z1, uint32_t rgb1, int32_t u1, int32_t v1, int32_t q1,
                       int32_t x2, int32_t y2, int32_t z2, uint32_t rgb2, int32_t u2, int32_t v2, int32_t q2) {
    if (!dst.pixels || !tex.pixels || tex.width == 0 || tex.height == 0) return;
    const bool use_z = (zbuf && zbuf->pixels && zbuf->bpp == 16u &&
                        zbuf->width == dst.width && zbuf->height == dst.height);
    if (dst.is_vram && tex.is_vram && (!use_z || zbuf->is_vram) && dev && dev->hw_draw_tex_tri) {
        if (dev->hw_draw_tex_tri(dev, dst.vram_off, dst.stride,
                                 use_z ? zbuf->vram_off : 0xFFFFFFFFu, z_write,
                                 tex.vram_off, tex.width, tex.height,
                                 x0, y0, z0, rgb0, u0, v0, q0,
                                 x1, y1, z1, rgb1, u1, v1, q1,
                                 x2, y2, z2, rgb2, u2, v2, q2)) {
            return;
        }
    }

    struct Vtx { int32_t x, y; float z, r, g, b, s, t, q; };
    auto make_v = [](int32_t x, int32_t y, int32_t z, uint32_t rgb, int32_t u16, int32_t v16, int32_t q16) -> Vtx {
        const float q = (q16 > 0) ? (static_cast<float>(q16) / 65536.0f) : 1.0f;
        return Vtx{
            x, y, static_cast<float>(z),
            static_cast<float>((rgb >> 16) & 0xFFu),
            static_cast<float>((rgb >> 8) & 0xFFu),
            static_cast<float>(rgb & 0xFFu),
            (static_cast<float>(u16) / 65536.0f) * q,
            (static_cast<float>(v16) / 65536.0f) * q,
            q,
        };
    };
    Vtx p0 = make_v(x0, y0, z0, rgb0, u0, v0, q0),
        p1 = make_v(x1, y1, z1, rgb1, u1, v1, q1),
        p2 = make_v(x2, y2, z2, rgb2, u2, v2, q2);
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
    const float dz_dx = grad_x(p0.z, p1.z, p2.z);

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
        float sA = p0.s + (p2.s - p0.s) * fA, tA = p0.t + (p2.t - p0.t) * fA, qA = p0.q + (p2.q - p0.q) * fA, zA = p0.z + (p2.z - p0.z) * fA;

        int32_t xB = p1.x;
        float rB = p1.r, gB = p1.g, bB = p1.b, sB = p1.s, tB = p1.t, qB = p1.q, zB = p1.z;
        if (y < p1.y && p1.y > p0.y) {
            const float fB = static_cast<float>(y - p0.y) * inv_dy01;
            xB = p0.x + static_cast<int32_t>(static_cast<float>(p1.x - p0.x) * fB);
            rB = p0.r + (p1.r - p0.r) * fB; gB = p0.g + (p1.g - p0.g) * fB; bB = p0.b + (p1.b - p0.b) * fB;
            sB = p0.s + (p1.s - p0.s) * fB; tB = p0.t + (p1.t - p0.t) * fB; qB = p0.q + (p1.q - p0.q) * fB; zB = p0.z + (p1.z - p0.z) * fB;
        } else if (p2.y > p1.y) {
            const float fB = static_cast<float>(y - p1.y) * inv_dy12;
            xB = p1.x + static_cast<int32_t>(static_cast<float>(p2.x - p1.x) * fB);
            rB = p1.r + (p2.r - p1.r) * fB; gB = p1.g + (p2.g - p1.g) * fB; bB = p1.b + (p2.b - p1.b) * fB;
            sB = p1.s + (p2.s - p1.s) * fB; tB = p1.t + (p2.t - p1.t) * fB; qB = p1.q + (p2.q - p1.q) * fB; zB = p1.z + (p2.z - p1.z) * fB;
        }

        int32_t xL = xA, xR = xB;
        float rL = rA, gL = gA, bL = bA, sL = sA, tL = tA, qL = qA, zL = zA;
        if (xA > xB) {
            xL = xB; xR = xA; rL = rB; gL = gB; bL = bB; sL = sB; tL = tB; qL = qB; zL = zB;
        }
        if (xL < 0) {
            const float skip = static_cast<float>(-xL);
            rL += skip * dr_dx; gL += skip * dg_dx; bL += skip * db_dx;
            sL += skip * ds_dx; tL += skip * dt_dx; qL += skip * dq_dx; zL += skip * dz_dx;
            xL = 0;
        }
        if (xR > max_w) xR = max_w;
        volatile uint32_t* line = dst.pixels + static_cast<uint32_t>(y) * dst.stride;
        volatile uint16_t* zline = use_z ? (reinterpret_cast<volatile uint16_t*>(zbuf->pixels) + static_cast<uint32_t>(y) * zbuf->stride) : nullptr;
        for (int32_t x = xL; x < xR; ++x) {
            bool pass = true;
            uint16_t zv = 0;
            if (zline) {
                zv = (zL <= 0.0f) ? 0u : ((zL >= 65535.0f) ? 65535u : static_cast<uint16_t>(zL));
                pass = (zv < abi::le16_to_cpu(zline[x]));
            }
            if (pass) {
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
                if (zline && z_write) zline[x] = abi::cpu_to_le16(zv);
            }
            rL += dr_dx; gL += dg_dx; bL += db_dx;
            sL += ds_dx; tL += dt_dx; qL += dq_dx; zL += dz_dx;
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
                const bool vsync = (words >= 7u) ? ((arg(6) & abi::kPageFlipFlagVsync) != 0u) : true;
                if (src.is_vram && dev->hw_set_scanout) {
                    dev->hw_set_scanout(dev, src.vram_off, vsync);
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
        } else if (op == abi::GpuCmdOp::k3dSetState && words >= 3u) {
            g_zbuf_handle    = arg(1);
            g_3d_state_flags = arg(2);
        } else if (op == abi::GpuCmdOp::k3dClearDepth && words >= 3u) {
            SurfaceView zbuf{};
            if (resolve_surface(dev, arg(1), &zbuf)) {
                surf_clear_z16(dev, zbuf, static_cast<uint16_t>(arg(2) & 0xFFFFu));
            }
        } else if (op == abi::GpuCmdOp::k3dDrawTris && words >= 3u) {
            SurfaceView dst{};
            const uint32_t tri_cnt = arg(2);
            if (3u + tri_cnt * 9u <= words && resolve_surface(dev, arg(1), &dst)) {
                for (uint32_t ti = 0; ti < tri_cnt; ++ti) {
                    const uint16_t b = static_cast<uint16_t>(3u + ti * 9u);
                    surf_draw_gouraud_tri(dev, dst, nullptr, false,
                                          static_cast<int32_t>(arg(b + 0)), static_cast<int32_t>(arg(b + 1)), 0, arg(b + 2),
                                          static_cast<int32_t>(arg(b + 3)), static_cast<int32_t>(arg(b + 4)), 0, arg(b + 5),
                                          static_cast<int32_t>(arg(b + 6)), static_cast<int32_t>(arg(b + 7)), 0, arg(b + 8));
                }
            }
        } else if (op == abi::GpuCmdOp::k3dDrawTrisZ && words >= 3u) {
            SurfaceView dst{}, zbuf{};
            const uint32_t tri_cnt = arg(2);
            const bool want_z = ((g_3d_state_flags & abi::k3dStateDepthTest) != 0u) &&
                                g_zbuf_handle != 0u && resolve_surface(dev, g_zbuf_handle, &zbuf);
            const bool z_write = (g_3d_state_flags & abi::k3dStateDepthWrite) != 0u;
            if (3u + tri_cnt * 12u <= words && resolve_surface(dev, arg(1), &dst)) {
                for (uint32_t ti = 0; ti < tri_cnt; ++ti) {
                    const uint16_t b = static_cast<uint16_t>(3u + ti * 12u);
                    surf_draw_gouraud_tri(dev, dst, want_z ? &zbuf : nullptr, z_write,
                                          static_cast<int32_t>(arg(b + 0)), static_cast<int32_t>(arg(b + 1)), static_cast<int32_t>(arg(b + 2)),  arg(b + 3),
                                          static_cast<int32_t>(arg(b + 4)), static_cast<int32_t>(arg(b + 5)), static_cast<int32_t>(arg(b + 6)),  arg(b + 7),
                                          static_cast<int32_t>(arg(b + 8)), static_cast<int32_t>(arg(b + 9)), static_cast<int32_t>(arg(b + 10)), arg(b + 11));
                }
            }
        } else if (op == abi::GpuCmdOp::kTexUpload && words >= 6u) {
            SurfaceView tex{};
            const uint32_t x = arg(2), y = arg(3), w = arg(4), h = arg(5);
            if (w > 0 && h > 0 && static_cast<uint64_t>(w) * h <= words - 6u &&
                resolve_surface(dev, arg(1), &tex) && tex.pixels &&
                x + w <= tex.width && y + h <= tex.height) {
                if (dev->hw_upload_tex && static_cast<uint64_t>(w) * h <= 512u) {
                    uint32_t tmp[512];
                    const uint32_t count = w * h;
                    for (uint32_t i = 0; i < count; ++i) {
                        tmp[i] = arg(static_cast<uint16_t>(6u + i));
                    }
                    if (dev->hw_upload_tex(dev, tex.vram_off, tex.width, tex.height, x, y, w, h, tmp)) {
                        off += static_cast<size_t>(words) * 4u;
                        continue;
                    }
                }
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
                    surf_draw_tex_tri(dev, dst, tex, nullptr, false,
                                      static_cast<int32_t>(arg(b + 0)),  static_cast<int32_t>(arg(b + 1)),  0, arg(b + 2),
                                      static_cast<int32_t>(arg(b + 3)),  static_cast<int32_t>(arg(b + 4)),  static_cast<int32_t>(arg(b + 5)),
                                      static_cast<int32_t>(arg(b + 6)),  static_cast<int32_t>(arg(b + 7)),  0, arg(b + 8),
                                      static_cast<int32_t>(arg(b + 9)),  static_cast<int32_t>(arg(b + 10)), static_cast<int32_t>(arg(b + 11)),
                                      static_cast<int32_t>(arg(b + 12)), static_cast<int32_t>(arg(b + 13)), 0, arg(b + 14),
                                      static_cast<int32_t>(arg(b + 15)), static_cast<int32_t>(arg(b + 16)), static_cast<int32_t>(arg(b + 17)));
                }
            }
        } else if (op == abi::GpuCmdOp::k3dDrawTexTrisZ && words >= 4u) {
            SurfaceView dst{}, tex{}, zbuf{};
            const uint32_t tri_cnt = arg(3);
            const bool want_z = ((g_3d_state_flags & abi::k3dStateDepthTest) != 0u) &&
                                g_zbuf_handle != 0u && resolve_surface(dev, g_zbuf_handle, &zbuf);
            const bool z_write = (g_3d_state_flags & abi::k3dStateDepthWrite) != 0u;
            if (4u + tri_cnt * 21u <= words &&
                resolve_surface(dev, arg(1), &dst) &&
                resolve_surface(dev, arg(2), &tex)) {
                for (uint32_t ti = 0; ti < tri_cnt; ++ti) {
                    const uint16_t b = static_cast<uint16_t>(4u + ti * 21u);
                    surf_draw_tex_tri(dev, dst, tex, want_z ? &zbuf : nullptr, z_write,
                                      static_cast<int32_t>(arg(b + 0)),  static_cast<int32_t>(arg(b + 1)),  static_cast<int32_t>(arg(b + 2)),  arg(b + 3),
                                      static_cast<int32_t>(arg(b + 4)),  static_cast<int32_t>(arg(b + 5)),  static_cast<int32_t>(arg(b + 6)),
                                      static_cast<int32_t>(arg(b + 7)),  static_cast<int32_t>(arg(b + 8)),  static_cast<int32_t>(arg(b + 9)),  arg(b + 10),
                                      static_cast<int32_t>(arg(b + 11)), static_cast<int32_t>(arg(b + 12)), static_cast<int32_t>(arg(b + 13)),
                                      static_cast<int32_t>(arg(b + 14)), static_cast<int32_t>(arg(b + 15)), static_cast<int32_t>(arg(b + 16)), arg(b + 17),
                                      static_cast<int32_t>(arg(b + 18)), static_cast<int32_t>(arg(b + 19)), static_cast<int32_t>(arg(b + 20)));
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
        const uint32_t bpp = req.bpp ? req.bpp : ((req.flags & abi::kGemFlagDepth) ? 16u : 32u);
        const uint32_t pitch = (w == dev->width && bpp == dev->bpp) ? dev->pitch : (w * (bpp / 8u));
        const uint32_t bytes = pitch * h;
        size_t slot = kMaxGemBos;
        for (size_t i = 0; i < kMaxGemBos; ++i) {
            if (!g_gem_bos[i].used) { slot = i; break; }
        }
        if (slot == kMaxGemBos || bytes == 0) {
            resp.status = abi::kErrNoMem;
        } else if ((req.flags & (abi::kGemFlagVram | abi::kGemFlagScanout | abi::kGemFlagDepth)) != 0u) {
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
                // back non-scanout texture/depth BOs with anonymous kMap RAM pages (up to 2 MiB).
                if ((req.flags & abi::kGemFlagScanout) == 0u && aligned_sz <= 2u * 1024u * 1024u) {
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
                dev->hw_set_scanout(dev, s.vram_off, false);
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
                const bool vsync = (req.flags & abi::kPageFlipFlagVsync) != 0u;
                dev->hw_set_scanout(dev, src.vram_off, vsync);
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
