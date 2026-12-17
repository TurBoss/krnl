// Host test: copies between images and buffers by the driver, by the CPU in turns, and in the driver's texture layout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "mock_kernel.h"
#include "core/pipe.h"
#include "drivers/fb_drv.h"
#include <random>

using abi::GpuCmdOp;
using abi::PipeFmt;
namespace P = gpu::pipe;

namespace {

int g_checks, g_failed;
void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) ++g_failed, printf("FAIL %s\n", what);
}

constexpr size_t kVram = 64u << 20;
std::vector<uint32_t> g_vram(kVram / 4);
uint8_t* vram() { return reinterpret_cast<uint8_t*>(g_vram.data()); }
fb::FbDev g_card;
bool g_own_layout;            // the driver keeps textures inverted
uint64_t g_read;              // bytes by hw_read_rect
int g_linear, g_rows, g_refuse; // refuse: calls of the copy hooks that succeed before one fails, -1: none fails

bool refused() { return g_refuse >= 0 && g_refuse-- == 0; }

struct Client {
    uint32_t pid, shm;
    explicit Client(uint32_t p) : pid(p), shm(100 + p) { mock::g_kernel.shm[shm].resize(1u << 20); }
    uint8_t* mem() { return mock::g_kernel.shm[shm].data(); }
    void post(mock::Request& r, const abi::DrmReq& q) {
        memcpy(mem(), &q, sizeof(q));
        mock::g_kernel.post(r, pid, abi::OpCode::kWrite, shm, sizeof(q));
    }
    int32_t call(const abi::DrmReq& q) {
        mock::Request r;
        return post(r, q), mock::g_kernel.wait(r);
    }
    abi::DrmResp create(abi::DrmReq r) {
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
        abi::DrmResp a{};
        if (call(r) < 0) return a;
        mock::Request q;
        mock::g_kernel.post(q, pid, abi::OpCode::kRead, shm, sizeof(a));
        mock::g_kernel.wait(q);
        return memcpy(&a, mem(), sizeof(a)), a;
    }
    void close(uint32_t h) {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemClose), r.handle = h;
        call(r);
    }
    abi::DrmReq stream(std::vector<uint32_t> cmd) {
        cmd.insert(cmd.begin(), static_cast<uint32_t>(GpuCmdOp::kPipeCopyTexBuffer) | static_cast<uint32_t>(cmd.size() + 1) << 16);
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit), r.cs_bytes = static_cast<uint32_t>(cmd.size() * 4);
        r.cs_shm_id = shm, r.cs_shm_off = 4096;
        memcpy(mem() + 4096, cmd.data(), cmd.size() * 4);
        return r;
    }
};

struct Image {
    abi::DrmResp bo;
    P::Texture t;
    uint64_t size = 0;
};

Image image(Client& c, PipeFmt f, uint32_t w, uint32_t h, uint32_t layers, uint32_t levels) {
    Image i;
    abi::DrmReq r{};
    r.flags = abi::kGemFlagTexture, r.width = w, r.height = h, r.fmt = static_cast<uint32_t>(f), r.levels = levels, r.depth = layers;
    r.target = static_cast<uint32_t>(layers > 1 ? abi::PipeTexTarget::k2DArray : abi::PipeTexTarget::k2D);
    i.bo = c.create(r);
    i.t.fmt = f, i.t.width = w, i.t.height = h, i.t.depth = layers, i.t.levels = levels;
    i.t.target = layers > 1 ? abi::PipeTexTarget::k2DArray : abi::PipeTexTarget::k2D;
    i.size = P::linear_size(f, i.t.target, w, h, layers, levels);
    return i;
}

abi::DrmResp buffer(Client& c, uint32_t bytes) {
    abi::DrmReq r{};
    r.flags = abi::kGemFlagBuffer, r.width = bytes;
    return c.create(r);
}

bool check_bo(const abi::DrmResp& b) {
    const bool ok = b.handle && b.vram_off;
    if (!ok) check(false, "buffer object in VRAM");
    return ok;
}

enum Mode { kDriver, kRefusing, kCpu, kOwnLayout };

// One random region against a copy byte by byte
void random_copy(Client& c, std::mt19937& rng, Mode mode) {
    constexpr PipeFmt kFmts[] = {PipeFmt::kR8Unorm, PipeFmt::kR16Float, PipeFmt::kB8G8R8A8Unorm, PipeFmt::kR32G32Uint,
                                 PipeFmt::kR32G32B32A32Float, PipeFmt::kBc1Unorm, PipeFmt::kZ24UnormS8Uint, PipeFmt::kZ32Float};
    auto up_to = [&](uint32_t n) { return static_cast<uint32_t>(rng() % (n + 1)); };
    const PipeFmt f = kFmts[rng() % std::size(kFmts)];
    const P::FmtInfo& fi = P::fmt_info(f);
    const uint32_t bw = fi.compressed ? 4 : 1, layers = 1 + up_to(2), levels = 1 + up_to(2);
    const Image img = image(c, f, 64 + up_to(400), 64 + up_to(400), layers, levels);
    const uint32_t level = up_to(levels - 1), lw = img.t.width >> level, lh = img.t.height >> level;
    const bool whole = rng() % 3 == 0, to_buf = rng() & 1;
    const uint32_t x = whole ? 0 : up_to(lw / bw - 1) * bw, y = whole ? 0 : up_to(lh / bw - 1) * bw;
    uint32_t w = whole || rng() % 4 == 0 ? lw - x : (1 + up_to((lw - x) / bw)) * bw, h = whole ? lh : (1 + up_to((lh - y) / bw)) * bw;
    w = w > lw - x ? lw - x : w, h = h > lh - y ? lh - y : h;
    const uint32_t layer = up_to(layers - 1), n = 1 + up_to(layers - layer - 1), cols = (w + bw - 1) / bw, rows = (h + bw - 1) / bw;
    const uint32_t aspect = f == PipeFmt::kZ24UnormS8Uint ? (rng() % 3) * abi::kPipeCopyDepth : 0;
    const uint32_t tb = aspect == abi::kPipeCopyStencil ? 1 : fi.bytes;
    const uint32_t row = cols * tb, row_bytes = row + (whole ? 0 : up_to(5) * tb), layer_bytes = row_bytes * (rows + (whole ? 0 : up_to(3)));
    const uint32_t off = up_to(40) * tb, bytes = off + layer_bytes * n;
    const abi::DrmResp buf = buffer(c, bytes);
    if (!check_bo(img.bo) || !check_bo(buf)) return;
    uint8_t *t = vram() + img.bo.vram_off, *b = vram() + buf.vram_off;
    std::vector<uint8_t> tex(img.size), mem(bytes);
    for (uint8_t& v : tex) v = static_cast<uint8_t>(rng());
    for (uint8_t& v : mem) v = static_cast<uint8_t>(rng());
    const uint8_t flip = mode == kOwnLayout ? 0xff : 0;
    for (size_t i = 0; i < tex.size(); ++i) t[i] = tex[i] ^ flip;
    memcpy(b, mem.data(), bytes);
    const uint32_t pitch = (lw + bw - 1) / bw * fi.bytes;
    for (uint32_t l = 0; l < n; ++l)
        for (uint32_t r = 0; r < rows; ++r)
            for (uint32_t i = 0; i < cols; ++i)
                for (uint32_t k = 0; k < tb; ++k) {
                    uint8_t& m = mem[off + l * layer_bytes + r * row_bytes + i * tb + k];
                    uint8_t& v = tex[P::linear_offset(img.t, level, layer + l) + (y / bw + r) * pitch + (x / bw + i) * fi.bytes +
                                     (aspect == abi::kPipeCopyStencil ? 3 : k)];
                    const bool none = aspect == abi::kPipeCopyDepth && k == 3;
                    if (to_buf) m = none ? 0 : v;
                    else if (!none) v = m;
                }
    g_refuse = mode == kRefusing ? static_cast<int>(up_to(1)) : -1;
    const int32_t rc = c.call(c.stream({(to_buf ? abi::kPipeCopyToBuffer : 0) | aspect, img.bo.handle, level, layer, x, y, w, h, n,
                                        buf.handle, off, row_bytes, layer_bytes}));
    bool ok = rc >= 0 && !memcmp(b, mem.data(), bytes);
    for (size_t i = 0; ok && i < tex.size(); ++i) ok = t[i] == (tex[i] ^ flip);
    check(ok, "random copy");
    if (!ok) printf("  mode %d fmt %u level %u layer %u+%u at %u,%u %ux%u aspect %u to_buf %d rc %d\n", mode, static_cast<uint32_t>(f), level, layer,
                    n, x, y, w, h, aspect, to_buf, rc);
    c.close(img.bo.handle), c.close(buf.handle);
}

// A large copy by the CPU leaves turns to others
void turns(Mode mode) {
    constexpr uint32_t kSize = 2048, kBytes = kSize * kSize * 4, kTurn = 256 * 1024;
    Client a(20), b(21);
    const Image img = image(a, PipeFmt::kB8G8R8A8Unorm, kSize, kSize, 1, 1);
    const abi::DrmResp buf = buffer(a, kBytes);
    check(check_bo(buffer(b, 64)), "buffer of the other client");
    if (!check_bo(img.bo) || !check_bo(buf)) return;
    memset(vram() + buf.vram_off, 0x5a, kBytes);
    const uint32_t polls = mock::g_kernel.polls;
    check(a.call(a.stream({0, img.bo.handle, 0, 0, 0, 0, kSize, kSize, 1, buf.handle, 0, kSize * 4, kBytes})) >= 0, "large copy");
    check(mock::g_kernel.polls - polls >= kBytes / kTurn - 1, "it looks for other requests between its parts");
    const uint8_t want = mode == kOwnLayout ? 0xa5 : 0x5a;
    bool ok = true;
    for (uint32_t i = 0; i < kBytes; ++i) ok &= vram()[img.bo.vram_off + i] == want;
    check(ok, "texels of the large copy");
    a.close(img.bo.handle), a.close(buf.handle);
}

// Reads of a buffer from any offset: only its ends may be left to the CPU
void reads(Client& c, std::mt19937& rng) {
    constexpr uint32_t kBytes = 300000;
    const abi::DrmResp buf = buffer(c, kBytes);
    if (!check_bo(buf)) return;
    uint8_t* b = vram() + buf.vram_off;
    for (uint32_t i = 0; i < kBytes; ++i) b[i] = static_cast<uint8_t>(rng());
    for (uint32_t i = 0; i < 200; ++i) {
        const bool odd = i % 4 == 3;
        const uint32_t off = i < 100 ? 16384 - i * 4 : static_cast<uint32_t>(rng() % 60000) & (odd ? ~0u : ~3u), n = 200000 + static_cast<uint32_t>(rng() % 9);
        abi::DrmReq q{};
        q.op = static_cast<uint32_t>(abi::DrmOp::kBufRead), q.handle = buf.handle, q.x = off, q.width = n;
        q.cs_shm_id = c.shm, q.cs_shm_off = 4096;
        g_read = 0;
        check(c.call(q) >= 0 && !memcmp(c.mem() + 4096, b + off, n), "bytes of a read");
        if (!(off & 3)) check(g_read + 2 * 256 + 4 >= n, "the GPU reads all but the ends");
    }
    c.close(buf.handle);
}

void set_mode(Mode m) {
    const bool gpu = m == kDriver || m == kRefusing;
    g_own_layout = m == kOwnLayout;
    g_card.pipe_copy = !gpu ? nullptr : [](fb::FbDev*, uint64_t d, uint64_t s, uint64_t n) {
        if (refused()) return false;
        return ++g_linear, memcpy(vram() + d, vram() + s, n), true;
    };
    g_card.pipe_copy_rows = !gpu ? nullptr : [](fb::FbDev*, uint64_t d, uint64_t dp, uint64_t s, uint64_t sp, uint32_t row, uint32_t rows) {
        if (refused()) return false;
        for (uint32_t r = 0; r < rows; ++r) memcpy(vram() + d + r * dp, vram() + s + r * sp, row);
        return ++g_rows, true;
    };
}

// Rows of a region of an inverted texture
template <typename Fn> bool own_rows(const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Fn fn) {
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    const uint32_t bw = fi.compressed ? 4 : 1, lw = t.width >> level ? t.width >> level : 1, row = (w + bw - 1) / bw * fi.bytes;
    for (uint32_t r = 0; r < (h + bw - 1) / bw; ++r) {
        uint8_t* at = vram() + t.mem.vram + P::linear_offset(t, level, layer) + (y / bw + r) * uint64_t{(lw + bw - 1) / bw * fi.bytes} + x / bw * fi.bytes;
        for (uint32_t i = 0; i < row; ++i) fn(at[i], size_t{r} * row + i);
    }
    return true;
}

} // namespace

fb::FbDev* fb::probe_fb(abi::IoRing&) {
    fb::FbDev& d = g_card;
    d.name = "mock", d.pixels = g_vram.data(), d.hw_present = true;
    d.width = 320, d.height = 200, d.pitch = 1280, d.bpp = 32, d.fb_bytes = 1280 * 200, d.vram_bytes = kVram;
    d.pipe_draw = [](fb::FbDev*, P::State&, const P::Draw&) { return false; };
    d.hw_read_rect = [](fb::FbDev*, uint64_t off, uint32_t level, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t* to) {
        if (uint64_t{w} * h < 64) return false; // faster with the CPU
        for (uint32_t r = 0; r < h; ++r) memcpy(to + size_t{r} * w, vram() + off + level + (y + r) * uint64_t{pitch} + x * 4, w * 4);
        return g_read += uint64_t{w} * h * 4, true;
    };
    d.pipe_tex_size = [](fb::FbDev*, const P::Texture& t) {
        return g_own_layout ? P::linear_size(t.fmt, t.target, t.width, t.height, t.depth, t.levels) : 0;
    };
    d.pipe_tex_write = [](fb::FbDev*, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* p) {
        return own_rows(t, level, layer, x, y, w, h, [&](uint8_t& v, size_t i) { v = ~static_cast<const uint8_t*>(p)[i]; });
    };
    d.pipe_tex_read = [](fb::FbDev*, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* p) {
        return own_rows(t, level, layer, x, y, w, h, [&](uint8_t& v, size_t i) { static_cast<uint8_t*>(p)[i] = ~v; });
    };
    return &d;
}

int main() {
    std::thread(server_main, 0).detach();
    std::mt19937 rng(1);
    Client c(10);
    for (const Mode m : {kDriver, kRefusing, kCpu, kOwnLayout}) {
        const int copies = g_linear, rows = g_rows;
        set_mode(m);
        for (int i = 0; i < 400; ++i) random_copy(c, rng, m);
        if (m == kDriver) check(g_linear > copies && g_rows > rows, "the driver copied");
        if (m == kCpu || m == kOwnLayout) turns(m);
    }
    reads(c, rng);
    printf("copy_test: %d checks, %d failed, %d + %d copies by the driver\n", g_checks, g_failed, g_linear, g_rows);
    fflush(stdout);
    _Exit(g_failed != 0);
}
