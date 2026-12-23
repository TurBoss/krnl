// Textures and depth in the hardware's layout (render_native.cc); included by xe_test.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
extern "C" uint64_t isl_ref_init(int kind, int bytes, int compressed, int dim, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t layers, uint32_t out[5]);
extern "C" uint64_t isl_ref_hiz(uint32_t out[2]);
extern "C" void isl_ref_pos(uint32_t level, uint32_t layer, uint32_t z, uint32_t* x, uint32_t* y);

void test_native_layout(Device& d) {
    section("native layouts against isl");
    using T = abi::PipeTexTarget;
    using F = abi::PipeFmt;
    const F color[] = {F::kR8Unorm, F::kR16Uint, F::kR8G8B8A8Unorm, F::kR16G16B16A16Float, F::kR32G32B32A32Float, F::kBc1Unorm, F::kBc3Unorm};
    const F depth[] = {F::kZ16Unorm, F::kZ32Float, F::kZ24UnormS8Uint, F::kZ32FloatS8X24Uint};
    const T targets[] = {T::k2D, T::k2DArray, T::kCube, T::kCubeArray, T::k3D, T::k1D, T::k1DArray};
    uint32_t bad = 0, seen = 0;
    std::mt19937 rng(12);
    auto rnd = [&](uint32_t n) { return uint32_t(rng() % n); };
    for (uint32_t i = 0; i < 20000; ++i) {
        const bool zs = i % 3 == 0;
        P::Texture t;
        t.fmt = zs ? depth[rnd(4)] : color[rnd(7)], t.target = targets[rnd(7)];
        const bool compressed = P::fmt_info(t.fmt).compressed, one = t.target == T::k1D || t.target == T::k1DArray, vol = t.target == T::k3D;
        const bool cube = t.target == T::kCube || t.target == T::kCubeArray;
        if ((zs && vol) || (one && compressed)) continue;
        const uint32_t most = i % 50 ? 300 : 5000;
        t.width = 1 + rnd(most), t.height = one ? 1 : cube ? t.width : 1 + rnd(most);
        t.depth = t.target == T::kCube ? 6 : t.target == T::kCubeArray ? 6 * (1 + rnd(3)) : vol || t.target == T::k2DArray || t.target == T::k1DArray ? 1 + rnd(20) : 1;
        uint32_t full = 1;
        for (uint32_t m = t.width | t.height | (vol ? t.depth : 0); m > 1; m >>= 1) ++full;
        t.levels = rnd(3) ? 1 + rnd(full) : 1;
        for (int kind = zs ? 1 : 0; kind <= (zs && P::fmt_has_stencil(t.fmt) ? 2 : zs ? 1 : 0); ++kind) {
            const uint32_t bytes = kind == 0 ? P::fmt_info(t.fmt).bytes : kind == 2 ? 1 : t.fmt == F::kZ16Unorm ? 2 : 4;
            const TexLayout y = native_layout(d, t, ShadowKind(kind == 0 ? int(ShadowKind::kColor) : kind == 1 ? int(ShadowKind::kDepth) : int(ShadowKind::kStencil)), bytes);
            uint32_t ref[5];
            // 1D depth is a 2D surface
            const uint64_t size = isl_ref_init(kind, bytes, compressed, one && !zs ? 1 : vol ? 3 : 2, t.width, t.height, vol ? t.depth : 1, t.levels, vol ? 1 : t.depth, ref);
            ++seen;
            bool ok = size && y.pitch == ref[0] && y.tiled == (ref[4] != 0) && y.bytes >= size && y.bytes <= size + 4096;
            if (y.tiled) ok &= y.qpitch == ref[1] && y.halign == ref[2] && y.valign == ref[3];
            for (uint32_t k = 0; ok && k < 8; ++k) {
                const uint32_t l = rnd(t.levels), n = vol ? minify(t.depth, l) : t.depth, s = rnd(n);
                uint32_t x, yy;
                isl_ref_pos(l, vol ? 0 : s, vol ? s : 0, &x, &yy);
                const TexPos p = native_pos(d, t, y, l, s);
                ok &= p.x == x && p.y == yy;
            }
            if (kind == 1 && ok) {
                uint32_t h[2];
                HizSurf z;
                const uint64_t hiz = isl_ref_hiz(h);
                ok = hiz && hiz_place(d, t, 0, z) && z.pitch == h[0] && z.qpitch == h[1] && hiz_size(d, t) == hiz;
                if (!ok && !bad) printf("  hiz pitch %u/%u qpitch %u/%u size %llu/%llu\n", z.pitch, h[0], z.qpitch, h[1], (unsigned long long)hiz_size(d, t), (unsigned long long)hiz);
            }
            if (!ok && bad++ < 8)
                printf("  fmt %u target %u %ux%ux%u levels %u kind %d: pitch %u/%u qpitch %u/%u align %ux%u/%ux%u tiled %d/%u bytes %llu/%llu\n", unsigned(t.fmt),
                       unsigned(t.target), t.width, t.height, t.depth, t.levels, kind, y.pitch, ref[0], y.qpitch, ref[1], y.halign, y.valign, ref[2], ref[3],
                       y.tiled, ref[4], (unsigned long long)y.bytes, (unsigned long long)size);
        }
    }
    printf("  %u layouts\n", seen);
    CHECK(seen > 10000);
    CHECK_EQ(bad, 0u);
}

// A surface as the hardware addresses it, from its decoded state
struct Img {
    sim::Sim& s;
    uint64_t base;
    uint32_t w, h, pitch, qpitch, halign, valign, lod, layer, bytes, chan[4] = {}, at[4] = {}, n = 0;
    bool tiled;
    uint32_t sel[4];
    Img(sim::Sim& sim, const std::string& t, bool target) : s(sim) {
        base = hex_field(t, "Surface Base Address"), w = uint32_t(hex_field(t, "Width")) + 1, h = uint32_t(hex_field(t, "Height")) + 1;
        pitch = uint32_t(hex_field(t, "Surface Pitch")) + 1, qpitch = uint32_t(hex_field(t, "Surface QPitch")) * 4;
        halign = 2u << hex_field(t, "Surface Horizontal Alignment"), valign = 2u << hex_field(t, "Surface Vertical Alignment");
        lod = uint32_t(hex_field(t, target ? "MIP Count / LOD" : "Surface Min LOD")), layer = uint32_t(hex_field(t, "Minimum Array Element"));
        tiled = has_str(t, "YMAJOR");
        CHECK(tiled || (has_str(t, "LINEAR") && !lod && !layer));
        const std::string f = field(t, "Surface Format");
        uint32_t bit = 0;
        const size_t open = f.find("FORMAT_") + 6, under = f.find("_UINT");
        CHECK(under != std::string::npos);
        for (size_t i = open + 1; i < under;) { // <channel><bits>...
            const size_t c = std::string("RGBA").find(f[i]);
            uint32_t bits = 0;
            for (++i; i < under && isdigit(f[i]); ++i) bits = bits * 10 + uint32_t(f[i] - '0');
            if (c > 3 || !bits) { CHECK(!"format of a copy"); return; }
            chan[c] = bits, at[c] = bit, bit += bits, n |= 1u << c;
        }
        bytes = bit / 8;
        const char* names[] = {"Red", "Green", "Blue", "Alpha"};
        for (uint32_t c = 0; c < 4; ++c) sel[c] = uint32_t(hex_field(t, std::string("Shader Channel Select ") + names[c]));
    }
    uint32_t level(uint32_t v) const { return v >> lod ? v >> lod : 1; }
    uint8_t* texel(uint32_t x, uint32_t y) const {
        auto up = [](uint32_t v, uint32_t a) { return (v + a - 1) / a * a; };
        for (uint32_t k = 0; k < lod; ++k) {
            if (k == 1) x += up(w >> 1 ? w >> 1 : 1, halign);
            else y += up(h >> k ? h >> k : 1, valign);
        }
        y += layer * qpitch;
        const uint64_t b = uint64_t{x} * bytes;
        const uint64_t off = !tiled ? uint64_t{y} * pitch + b : uint64_t{y / 32} * pitch * 32 + b / 128 * 4096 + b % 128 / 16 * 512 + y % 32 * 16 + b % 16;
        uint64_t phys = 0, pte = 0;
        if (!s.ppgtt_xlate(base + off, phys, &pte)) return nullptr;
        if (pte & 1u << 11) return s.lmem + phys;
        const auto it = s.dma.find(phys >> 12);
        return it == s.dma.end() ? nullptr : it->second + phys % 4096;
    }
    void load(const uint8_t* p, uint32_t v[4]) const {
        uint32_t raw[4] = {0, 0, 0, 1};
        for (uint32_t c = 0; c < 4; ++c)
            if (n >> c & 1) raw[c] = 0, memcpy(&raw[c], p + at[c] / 8, chan[c] / 8);
        for (uint32_t c = 0; c < 4; ++c) v[c] = sel[c] == 0 ? 0 : sel[c] == 1 ? 1 : raw[sel[c] - 4];
    }
};

// Executes the texel copies of one batch as it is submitted
uint32_t g_copies;
void run_copies(sim::Sim& s, uint64_t va) {
    const std::string t = decode(s, va);
    CHECK_EQ(count(t, "unknown instruction"), 0u);
    const uint32_t n = uint32_t(count(t, "3DPRIMITIVE"));
    size_t at = 0;
    for (uint32_t i = 0; i < n; ++i) {
        at = t.find("3DPRIMITIVE", at + 1);
        const auto sf = ps_surfaces(s, t, i);
        if (sf.size() <= P::kMaxTargets) return CHECK(!"copy without a source");
        const Img dst(s, sf[0], true), src(s, sf[P::kMaxTargets], false);
        const size_t bl = t.rfind("3DSTATE_BLEND_STATE_POINTERS", at);
        uint32_t size = 0, mask = 0;
        const size_t vb = t.rfind("3DSTATE_VERTEX_BUFFERS", at), wd = t.find("Write Disable Alpha", bl);
        CHECK(wd < at);
        const char* names[] = {"Red", "Green", "Blue", "Alpha"};
        for (uint32_t c = 0; c < 4; ++c) mask |= (field(t, std::string("Write Disable ") + names[c], bl) == "false") << c;
        const auto* v = static_cast<const float*>(dec_lookup(&s, true, hex_field(t, "Buffer Starting Address", vb), &size));
        if (!v) return CHECK(!"vertices");
        const uint32_t w = dst.level(dst.w), h = dst.level(dst.h);
        auto win = [](float ndc, uint32_t dim) { return (ndc + 1) * 0.5f * float(dim); };
        const float x0 = win(v[0], w), x1 = win(v[8], w), y0 = win(v[1], h), y1 = win(v[17], h);
        uint32_t bad = 0;
        for (uint32_t y = uint32_t(lroundf(y0)); y < h && float(y) + 0.5f < y1; ++y)
            for (uint32_t x = uint32_t(lroundf(x0)); x < w && float(x) + 0.5f < x1; ++x) {
                const uint32_t sx = uint32_t(floorf(v[4] + (v[12] - v[4]) * (float(x) + 0.5f - x0) / (x1 - x0)));
                const uint32_t sy = uint32_t(floorf(v[5] + (v[21] - v[5]) * (float(y) + 0.5f - y0) / (y1 - y0)));
                const uint8_t* from = sx < src.level(src.w) && sy < src.level(src.h) ? src.texel(sx, sy) : nullptr;
                uint8_t* to = dst.texel(x, y);
                if (!from || !to) { ++bad; continue; }
                uint32_t c[4];
                src.load(from, c);
                for (uint32_t k = 0; k < 4; ++k)
                    if (dst.n & mask & 1u << k) memcpy(to + dst.at[k] / 8, &c[k], dst.chan[k] / 8);
            }
        CHECK_EQ(bad, 0u);
        ++g_copies;
    }
}

// Writes, reads, copies and moves of random regions against a plain image of each level and slice
void test_native_copies(sim::Sim& s, FbDev* fb) {
    section("copies of native textures");
    g_fb = fb;
    Device& d = dev(fb);
    using T = abi::PipeTexTarget;
    using F = abi::PipeFmt;
    auto* lm = s.lmem + d.scanout.lmem;
    std::mt19937 rng(7);
    auto rnd = [&](uint32_t n) { return uint32_t(rng() % n); };
    CHECK(gpu_idle(d));
    s.on_batch = [&](uint64_t va) { run_copies(s, va); };
    const F fmts[] = {F::kR8Unorm, F::kR16Uint, F::kR8G8B8A8Unorm, F::kB8G8R8A8Unorm, F::kR16G16B16A16Float, F::kR32G32B32A32Float, F::kBc1Unorm, F::kBc3Unorm,
                      F::kZ16Unorm, F::kZ32Float, F::kZ24UnormS8Uint, F::kZ32FloatS8X24Uint};
    const T targets[] = {T::k2D, T::k2DArray, T::kCube, T::k3D, T::k1DArray};
    constexpr uint64_t kTex = 64ull << 20, kBuf = 96ull << 20;
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 180 && bad < 6; ++i) {
        P::Texture t;
        t.fmt = fmts[i % 12], t.target = targets[rnd(5)];
        const P::FmtInfo& fi = P::fmt_info(t.fmt);
        const bool zs = fi.kind == P::kDepth;
        if ((zs && t.target == T::k3D) || (t.target == T::k1DArray && fi.compressed)) t.target = T::k2DArray;
        const bool one = t.target == T::k1DArray;
        const uint32_t bw = fi.compressed ? 4 : 1, bytes = fi.bytes;
        t.width = 1 + rnd(i % 5 ? 90 : 400), t.height = t.target == T::k1DArray ? 1 : t.target == T::kCube ? t.width : 1 + rnd(90);
        t.depth = t.target == T::kCube ? 6 : t.target == T::k2D ? 1 : 1 + rnd(5);
        uint32_t full = 1;
        for (uint32_t m = t.width | t.height; m > 1; m >>= 1) ++full;
        t.levels = 1 + rnd(full);
        const uint64_t size = fb->pipe_tex_size(fb, t);
        CHECK(size && size < (24u << 20));
        t.driver_layout = true, t.mem = {kTex, size};
        memset(lm + kTex, 0x5a, size + 4096);
        // what every image holds
        std::vector<std::vector<uint8_t>> ref;
        auto dims = [&](uint32_t l, uint32_t& w, uint32_t& h, uint32_t& n) {
            w = minify(t.width, l), h = minify(t.height, l), n = t.target == T::k3D ? minify(t.depth, l) : t.depth;
        };
        auto image = [&](uint32_t l, uint32_t z) -> std::vector<uint8_t>& { return ref[l * 8 + z]; };
        ref.resize(t.levels * 8);
        auto unused = [&](uint8_t* p) { if (t.fmt == F::kZ32FloatS8X24Uint) p[5] = p[6] = p[7] = 0; };
        for (uint32_t l = 0; l < t.levels; ++l) {
            uint32_t w, h, n;
            dims(l, w, h, n);
            const uint32_t row = (w + bw - 1) / bw * bytes, rows = (h + bw - 1) / bw;
            for (uint32_t z = 0; z < n; ++z) {
                auto& im = image(l, z);
                im.resize(size_t{row} * rows);
                for (auto& b : im) b = uint8_t(rng() >> 7);
                for (size_t k = 0; k < im.size(); k += bytes) unused(&im[k]);
                if (!fb->pipe_tex_write(fb, t, l, z, 0, 0, w, h, im.data())) ++bad, printf("  write refused: %s\n", fb->pipe_reason ? fb->pipe_reason : "?");
            }
        }
        auto verify = [&](const char* what) { // in memory, with the positions of isl
            CHECK(gpu_idle(d));
            uint32_t wrong = 0;
            uint64_t start = 0;
            for (int kind = zs ? 1 : 0; kind <= (zs && P::fmt_has_stencil(t.fmt) ? 2 : zs ? 1 : 0); ++kind) {
                const uint32_t pb = kind == 0 ? bytes : kind == 2 ? 1 : t.fmt == F::kZ16Unorm ? 2 : 4, skip = kind < 2 ? 0 : bytes == 8 ? 4 : 3;
                const uint32_t cmp = t.fmt == F::kZ24UnormS8Uint && kind == 1 ? 3 : pb;
                uint32_t o[5];
                const bool vol = t.target == T::k3D;
                const uint64_t sz = isl_ref_init(kind, int(pb), fi.compressed, one && !zs ? 1 : vol ? 3 : 2, t.width, t.height, vol ? t.depth : 1, t.levels, vol ? 1 : t.depth, o);
                for (uint32_t l = 0; l < t.levels; ++l) {
                    uint32_t w, h, n;
                    dims(l, w, h, n);
                    const uint32_t we = (w + bw - 1) / bw, he = (h + bw - 1) / bw;
                    for (uint32_t z = 0; z < n; ++z) {
                        uint32_t x0, y0;
                        isl_ref_pos(l, vol ? 0 : z, vol ? z : 0, &x0, &y0);
                        for (uint32_t y = 0; y < he; ++y)
                            for (uint32_t x = 0; x < we; ++x) {
                                const uint64_t b = uint64_t{x0 + x} * pb, yy = y0 + y;
                                const uint64_t off = !o[4] ? yy * o[0] + b : yy / 32 * o[0] * 32 + b / 128 * 4096 + b % 128 / 16 * 512 + yy % 32 * 16 + b % 16;
                                const uint8_t *got = lm + kTex + start + off, *want = &image(l, z)[(size_t{y} * we + x) * bytes + skip];
                                if (memcmp(got, want, cmp) && !wrong++)
                                    printf("  level %u slice %u (%ux%u) kind %d at %u,%u: %02x%02x want %02x%02x, pitch %u\n", l, z, we, he, kind, x, y, got[0], got[cmp - 1], want[0], want[cmp - 1], o[0]);
                            }
                    }
                }
                start += (sz + 4095) / 4096 * 4096;
            }
            for (uint32_t k = 0; k < 4096; ++k) wrong += lm[kTex + size + k] != 0x5a;
            if (wrong) ++bad, printf("  %s: fmt %u target %u %ux%ux%u levels %u: %u texels differ\n", what, unsigned(t.fmt), unsigned(t.target), t.width, t.height, t.depth, t.levels, wrong);
            return !wrong;
        };
        if (!verify("write")) continue;
        for (uint32_t k = 0; k < 10; ++k) {
            const uint32_t l = rnd(t.levels);
            uint32_t w, h, n;
            dims(l, w, h, n);
            const uint32_t z = rnd(n), we = (w + bw - 1) / bw, he = (h + bw - 1) / bw;
            const uint32_t x = rnd(we), y = rnd(he), rw = 1 + rnd(we - x), rh = 1 + rnd(he - y);
            auto px = [&](uint32_t v, uint32_t c, uint32_t most) { return (v + c) * bw < most ? c * bw : most - v * bw; };
            const P::Rect r{x * bw, y * bw, px(x, rw, w), px(y, rh, h)};
            auto& im = image(l, z);
            auto at = [&](uint32_t i, uint32_t j) { return &im[(size_t{y + j} * we + x + i) * bytes]; };
            const uint32_t op = rnd(4);
            if (op == 0) {
                std::vector<uint8_t> data(size_t{rw} * rh * bytes);
                for (auto& b : data) b = uint8_t(rng() >> 9);
                for (uint32_t j = 0; j < rh; ++j)
                    for (uint32_t i2 = 0; i2 < rw; ++i2) unused(&data[(size_t{j} * rw + i2) * bytes]), memcpy(at(i2, j), &data[(size_t{j} * rw + i2) * bytes], bytes);
                CHECK(fb->pipe_tex_write(fb, t, l, z, r.x, r.y, r.w, r.h, data.data()));
                if (!verify("partial write")) break;
            } else if (op == 1) {
                std::vector<uint8_t> data(size_t{rw} * rh * bytes + 16, 0x33);
                CHECK(fb->pipe_tex_read(fb, t, l, z, r.x, r.y, r.w, r.h, data.data()));
                uint32_t wrong = data[data.size() - 16] != 0x33;
                for (uint32_t j = 0; j < rh; ++j)
                    for (uint32_t i2 = 0; i2 < rw; ++i2) unused(&data[(size_t{j} * rw + i2) * bytes]), wrong += memcmp(at(i2, j), &data[(size_t{j} * rw + i2) * bytes], bytes) != 0;
                if (wrong) ++bad, printf("  read: fmt %u target %u level %u: %u texels differ\n", unsigned(t.fmt), unsigned(t.target), l, wrong);
            } else if (op == 2) { // with a buffer, whole texels or one aspect
                const bool has_s = P::fmt_has_stencil(t.fmt);
                const uint32_t aspect = !zs || !rnd(3) ? 0 : has_s && rnd(2) ? abi::kPipeCopyStencil : abi::kPipeCopyDepth;
                const uint32_t tb = aspect == abi::kPipeCopyStencil ? 1 : aspect && has_s ? 4 : bytes, skip = tb == 1 && has_s ? (bytes == 8 ? 4 : 3) : 0;
                const uint32_t pitch = (rw + rnd(9)) * tb, offset = rnd(50) * tb;
                const bool out = rnd(2);
                uint8_t* buf = lm + kBuf + offset;
                for (uint32_t b = 0; b < pitch * rh + 64; ++b) buf[b] = uint8_t(rng() >> 5);
                std::vector<uint8_t> was(buf, buf + pitch * rh + 64);
                if (!out && bytes == 8 && !aspect && zs) continue; // unused bytes of the source
                if (!fb->pipe_tex_copy(fb, t, l, z, r, aspect, kBuf + offset, pitch, out)) { ++bad, printf("  copy refused: fmt %u aspect %u: %s\n", unsigned(t.fmt), aspect, fb->pipe_reason ? fb->pipe_reason : "?"); break; }
                CHECK(gpu_idle(d));
                const uint32_t keep = t.fmt == F::kZ24UnormS8Uint && aspect == abi::kPipeCopyDepth ? 3 : tb;
                uint32_t wrong = 0;
                for (uint32_t j = 0; j < rh; ++j)
                    for (uint32_t i2 = 0; i2 < rw; ++i2) {
                        uint8_t* const row = &was[size_t{j} * pitch + size_t{i2} * tb];
                        if (out) {
                            memcpy(row, at(i2, j) + skip, keep);
                            if (keep == 3) row[3] = 0;
                            if (bytes == 8 && zs && !aspect) memset(row + 5, 0, 3), unused(buf + size_t{j} * pitch + size_t{i2} * tb);
                        } else {
                            memcpy(at(i2, j) + skip, row, keep);
                        }
                    }
                wrong = memcmp(was.data(), buf, was.size() - 64) != 0;
                if (wrong) ++bad, printf("  buffer: fmt %u target %u level %u aspect %u out %d\n", unsigned(t.fmt), unsigned(t.target), l, aspect, out);
                if (!verify("buffer copy")) break;
            } else if (!fi.compressed) { // within the image, overlapping
                const uint32_t dx = rnd(we - rw + 1), dy = rnd(he - rh + 1);
                P::Surface su;
                su.mem = t.mem, su.fmt = t.fmt, su.width = w, su.height = h, su.target = t.target, su.level = l, su.layer = z;
                su.tex_width = t.width, su.tex_height = t.height, su.depth = t.depth, su.levels = t.levels;
                const std::vector<uint8_t> was = im;
                for (uint32_t j = 0; j < rh; ++j) memcpy(&im[(size_t{dy + j} * we + dx) * bytes], &was[(size_t{y + j} * we + x) * bytes], size_t{rw} * bytes);
                if (!fb->pipe_blit(fb, su, {dx, dy, rw, rh}, su, r, abi::PipeFilter::kNearest, false, false)) { ++bad, printf("  move refused: %s\n", fb->pipe_reason ? fb->pipe_reason : "?"); break; }
                if (!verify("move")) { printf("  %u,%u %ux%u to %u,%u\n", x, y, rw, rh, dx, dy); break; }
            }
        }
    }
    CHECK(gpu_idle(d));
    s.on_batch = nullptr;
    CHECK_EQ(bad, 0u);
    CHECK(s.rcs.errors.empty());
    for (const auto& e : s.rcs.errors) printf("  rcs error: %s\n", e.c_str());
    printf("  %u copy draws\n", g_copies);
}

P::Texture native_tex(FbDev* fb, abi::PipeFmt f, abi::PipeTexTarget target, uint32_t w, uint32_t h, uint32_t n, uint32_t levels, uint64_t at) {
    P::Texture t;
    t.fmt = f, t.target = target, t.width = w, t.height = h, t.depth = n, t.levels = levels, t.driver_layout = true;
    t.mem = {at, fb->pipe_tex_size(fb, t)};
    CHECK(t.mem.size);
    return t;
}
P::Surface level_of(const P::Texture& t, uint32_t level, uint32_t layer, uint32_t layers = 1) {
    P::Surface z;
    z.mem = t.mem, z.fmt = t.fmt, z.target = t.target, z.width = minify(t.width, level), z.height = minify(t.height, level);
    z.tex_width = t.width, z.tex_height = t.height, z.depth = t.depth, z.levels = t.levels, z.level = level, z.layer = layer, z.layers = layers;
    return z;
}

// Draws, clears, samples and images of a level and layer use the texture where it is
void test_native_targets(sim::Sim& s, FbDev* fb) {
    section("draws with native textures");
    g_fb = fb;
    CHECK(fb->hw_set && fb->hw_set(fb, "hiz", 3, 0) && !fb->hw_set(fb, "hi", 2, 0));
    Device& d = dev(fb);
    using T = abi::PipeTexTarget;
    using F = abi::PipeFmt;
    auto texture = [&](F f, T target, uint32_t w, uint32_t h, uint32_t n, uint32_t levels, uint64_t at) { return native_tex(fb, f, target, w, h, n, levels, at); };
    const P::Texture col = texture(F::kR8G8B8A8Unorm, T::k2DArray, 200, 120, 6, 5, 64u << 20), zst = texture(F::kZ24UnormS8Uint, T::k2DArray, 200, 120, 6, 5, 72u << 20);
    P::State st;
    const S::Module vm = draw_vs(), fm = draw_fs();
    st.vs = fb->pipe_shader_create(fb, vm), st.fs = fb->pipe_shader_create(fb, fm), st.vs_ir = &vm, st.fs_ir = &fm;
    CHECK(st.vs && st.fs);
    float one[8] = {1, 1, 1, 1, 0, 0, 0, 0};
    for (uint32_t k = 0; k < 2; ++k) st.cb[k][0].cpu = reinterpret_cast<const uint8_t*>(one), st.cb[k][0].bytes = sizeof(one);
    st.vb[0].mem = {60u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, F::kR32G32B32A32Float, 16}, st.nattrib = 2;
    st.ncolor = 1, st.color[0] = level_of(col, 2, 3), st.zs = level_of(zst, 2, 4);
    st.ds.depth_test = st.ds.depth_write = st.ds.stencil = true, st.vp = {0, 0, 50, 30, 0, 1};
    st.tex[1][0].tex = texture(F::kR16G16B16A16Float, T::k2DArray, 64, 64, 4, 7, 80u << 20);
    st.tex[1][0].tex.first_layer = 1, st.tex[1][0].tex.layers = 2, st.tex[1][0].tex.base_level = 1, st.tex[1][0].tex.max_level = 3;
    P::Draw dr;
    dr.count = 3, dr.instances = 1;
    CHECK(gpu_idle(d));
    const size_t shadows = d.r3d->shadows.size();
    auto drawn = [&](size_t b0) {
        uint32_t n = 0;
        std::string t = decode_since(s, b0, &n);
        CHECK_EQ(count(t, "unknown instruction"), 0u);
        return t;
    };
    const uint64_t pool = d.scanout.gtt;
    {
        const size_t b0 = s.rcs.batches.size();
        CHECK(fb->pipe_draw(fb, st, dr));
        const std::string t = drawn(b0);
        CHECK_EQ(s.rcs.batches.size() - b0, 1u); // nothing is copied
        CHECK_EQ(count(t, "3DPRIMITIVE"), 1u);
        const auto sf = ps_surfaces(s, t, 0);
        CHECK(sf.size() > P::kMaxTargets);
        const std::string &rt = sf[0], &tx = sf[P::kMaxTargets];
        CHECK_EQ(hex_field(rt, "Surface Base Address"), pool + col.mem.vram);
        CHECK_EQ(hex_field(rt, "MIP Count / LOD"), 2u);
        CHECK_EQ(hex_field(rt, "Minimum Array Element"), 3u);
        CHECK_EQ(hex_field(rt, "Width"), 199u);
        CHECK_EQ(hex_field(rt, "Height"), 119u);
        CHECK(has_str(rt, "YMAJOR") && has_str(rt, "HALIGN_8") && has_str(rt, "R8G8B8A8_UNORM"));
        const size_t db = t.find("3DSTATE_DEPTH_BUFFER"), sb = t.find("3DSTATE_STENCIL_BUFFER");
        uint32_t o[5];
        const uint64_t depth = (isl_ref_init(1, 4, 0, 2, 200, 120, 1, 5, 6, o) + 4095) / 4096 * 4096;
        CHECK_EQ(hex_field(t, "Surface Base Address", db), pool + zst.mem.vram);
        CHECK_EQ(hex_field(t, "Surface Pitch", db), o[0] - 1);
        CHECK_EQ(hex_field(t, "Surface QPitch", db) * 4, o[1]);
        CHECK_EQ(hex_field(t, "    LOD", db), 2u);
        CHECK_EQ(hex_field(t, "Minimum Array Element", db), 4u);
        CHECK_EQ(hex_field(t, "Width", db), 199u);
        CHECK(isl_ref_init(2, 1, 0, 2, 200, 120, 1, 5, 6, o));
        CHECK_EQ(hex_field(t, "Surface Base Address", sb), pool + zst.mem.vram + depth);
        CHECK_EQ(hex_field(t, "Surface Pitch", sb), o[0] - 1);
        CHECK_EQ(hex_field(t, "Surf LOD", sb), 2u);
        CHECK_EQ(hex_field(t, "Minimum Array Element", sb), 4u);
        CHECK_EQ(hex_field(tx, "Surface Base Address"), pool + (80u << 20));
        CHECK(has_str(tx, "YMAJOR") && has_str(tx, "R16G16B16A16_FLOAT"));
        CHECK_EQ(hex_field(tx, "Minimum Array Element"), 1u);
        CHECK_EQ(hex_field(tx, "Depth"), 1u);
        CHECK_EQ(hex_field(t, "Clipped Drawing Rectangle X Max"), 49u);
        CHECK_EQ(hex_field(t, "Clipped Drawing Rectangle Y Max"), 29u);
    }
    { // clears of that level are draws into it
        const size_t b0 = s.rcs.batches.size();
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks, c.depth = 1;
        CHECK(fb->pipe_clear(fb, st, c));
        const std::string t = drawn(b0);
        const uint32_t n = uint32_t(count(t, "3DPRIMITIVE"));
        CHECK(n >= 2);
        const auto a = ps_surfaces(s, t, 0), z = ps_surfaces(s, t, 1);
        CHECK(!a.empty() && hex_field(a[0], "MIP Count / LOD") == 2 && hex_field(a[0], "Minimum Array Element") == 3);
        CHECK(!z.empty() && hex_field(z[0], "MIP Count / LOD") == 2 && hex_field(z[0], "Minimum Array Element") == 4);
        CHECK(!z.empty() && hex_field(z[0], "Surface Base Address") == pool + zst.mem.vram);
    }
    { // drawing depth, then sampling it: a batch each; more draws that sample it stay together
        P::State w = st, r = st;
        w.ds.stencil = false, r.zs = P::Surface{}, r.ds = {};
        r.tex[1][0].tex = zst;
        CHECK(gpu_idle(d));
        const size_t b0 = s.rcs.batches.size();
        CHECK(fb->pipe_draw(fb, w, dr) && fb->pipe_draw(fb, w, dr) && fb->pipe_draw(fb, r, dr) && fb->pipe_draw(fb, r, dr) && fb->pipe_draw(fb, r, dr));
        const std::string t = drawn(b0);
        CHECK_EQ(s.rcs.batches.size() - b0, 2u);
        const auto sf = ps_surfaces(s, t, 4);
        CHECK(sf.size() > P::kMaxTargets && hex_field(sf[P::kMaxTargets], "Surface Base Address") == pool + zst.mem.vram);
        CHECK(sf.size() > P::kMaxTargets && has_str(sf[P::kMaxTargets], "R24_UNORM_X8_TYPELESS"));
        // the stencil is a surface of its own
        r.tex[1][0].tex.stencil = true;
        const size_t b1 = s.rcs.batches.size();
        CHECK(fb->pipe_draw(fb, r, dr));
        const std::string u = drawn(b1);
        const auto ss = ps_surfaces(s, u, 0);
        CHECK(ss.size() > P::kMaxTargets && has_str(ss[P::kMaxTargets], "R8_UINT") && has_str(ss[P::kMaxTargets], "HALIGN_16") && has_str(ss[P::kMaxTargets], "VALIGN_8"));
    }
    CHECK_EQ(d.r3d->shadows.size(), shadows); // no copies of any of them
    CHECK(fb->hw_set(fb, "hiz", 3, 1));
    fb->pipe_shader_destroy(fb, st.vs), fb->pipe_shader_destroy(fb, st.fs);
    CHECK(s.rcs.errors.empty());
}

// Follows what the hardware would do with a depth texture and its hierarchical buffer, from the decoded batches
struct HizModel {
    struct Cell {
        bool depth = true, hiz = false, clear = false; // right on its own; has cleared blocks, whose value is
        float value = 0;
    };
    sim::Sim& s;
    P::Texture t;
    uint64_t base, hiz_at;
    std::vector<Cell> c;
    uint32_t bad = 0, clears = 0, resolves = 0, ambiguates = 0, draws = 0, reads = 0, writes = 0;
    HizModel(sim::Sim& sim, const P::Texture& x, uint64_t pool, uint64_t hiz) : s(sim), t(x), base(pool + x.mem.vram), hiz_at(base + hiz), c(x.levels * x.depth) {}
    Cell& at(uint32_t l, uint32_t k) { return c.at(l * t.depth + k); }
    void need(bool ok, const char* what, uint32_t l, uint32_t k) {
        if (!ok && bad++ < 10) printf("  level %u layer %u: %s\n", l, k, what);
    }
    void written(uint32_t l, uint32_t k, bool whole) {
        need(whole || at(l, k).depth, "partial write over unresolved depth", l, k);
        at(l, k) = Cell{}, ++writes;
    }
    // whole: writes cover their level
    void follow(const std::string& t0, bool whole) {
        uint32_t draw = 0;
        for (size_t p = 0;;) {
            const size_t a = t0.find("3DPRIMITIVE", p), b = t0.find("3DSTATE_WM_HZ_OP", p);
            if (a == std::string::npos && b == std::string::npos) return;
            p = (a < b ? a : b) + 1;
            const size_t db = t0.rfind("3DSTATE_DEPTH_BUFFER", p);
            const bool ours = db != std::string::npos && hex_field(t0, "Surface Base Address", db) == base && field(t0, "Surface Type", db).find("2D") != std::string::npos;
            const bool hiz = ours && field(t0, "Hierarchical Depth Buffer Enable", db) == "true";
            const uint32_t l = ours ? uint32_t(hex_field(t0, "    LOD", db)) : 0, k0 = ours ? uint32_t(hex_field(t0, "Minimum Array Element", db)) : 0;
            const uint32_t n = ours ? uint32_t(hex_field(t0, "Render Target View Extent", db)) + 1 : 0;
            const size_t cp = t0.find("3DSTATE_CLEAR_PARAMS", db);
            const float value = cp == std::string::npos ? 0 : strtof(field(t0, "Depth Clear Value", cp).c_str(), nullptr);
            if (hiz) {
                const size_t h = t0.find("3DSTATE_HIER_DEPTH_BUFFER", db);
                need(h < p && cp < p && hex_field(t0, "Surface Base Address", h) == hiz_at && field(t0, "Depth Clear Value Valid", cp) == "true", "hierarchical buffer state", l, k0);
            }
            if (b < a) {
                const bool cl = field(t0, "Depth Buffer Clear Enable", b) == "true", re = field(t0, "    Depth Buffer Resolve Enable", b) == "true";
                const bool am = field(t0, "Hierarchical Depth Buffer Resolve Enable", b) == "true";
                if (!cl && !re && !am) continue; // ends an operation, or the start of a draw batch
                const uint32_t w = minify(t.width, l), h = minify(t.height, l), x1 = uint32_t(hex_field(t0, "Clear Rectangle X Max", b)), y1 = uint32_t(hex_field(t0, "Clear Rectangle Y Max", b));
                need(cl + re + am == 1 && hiz && n == 1 && x1 >= w && x1 < w + 8 && !(x1 & 7) && y1 >= h && y1 < h + 4 && !(y1 & 3) && !hex_field(t0, "Clear Rectangle X Min", b), "operation", l, k0);
                need(t0.find("3DSTATE_WM_HZ_OP", b + 1) < t0.find("3DSTATE_DEPTH_BUFFER", b), "end of an operation", l, k0);
                const size_t dr = t0.rfind("3DSTATE_DRAWING_RECTANGLE", b);
                need(dr != std::string::npos && hex_field(t0, "Clipped Drawing Rectangle X Max", dr) + 1 >= x1 && hex_field(t0, "Clipped Drawing Rectangle Y Max", dr) + 1 >= y1, "drawing rectangle", l, k0);
                Cell& x = at(l, k0);
                if (cl) x = {false, true, true, value}, ++clears;
                if (re) need(x.hiz && (!x.clear || x.value == value), "resolve", l, k0), x.depth = true, x.clear = false, ++resolves;
                if (am) need(x.depth, "ambiguate over unresolved depth", l, k0), x.hiz = true, x.clear = false, ++ambiguates;
                continue;
            }
            const size_t ds = t0.rfind("3DSTATE_WM_DEPTH_STENCIL", a);
            const bool test = field(t0, "Depth Test Enable", ds) == "true", write = test && field(t0, "Depth Buffer Write Enable", ds) == "true";
            for (uint32_t k = k0; ours && test && k < k0 + n; ++k) {
                Cell& x = at(l, k);
                if (!hiz) {
                    if (write) written(l, k, whole);
                    else need(x.depth, "test against unresolved depth", l, k);
                    continue;
                }
                ++draws;
                need(x.hiz && (!x.clear || x.value == value), "depth test", l, k);
                if (write) x.depth = false;
            }
            const auto sf = ps_surfaces(s, t0, draw++);
            for (uint32_t i = 0; i < sf.size(); ++i) {
                if (hex_field(sf[i], "Surface Base Address") != base || has_str(field(sf[i], "Surface Type"), "NULL")) continue;
                const uint32_t lod = uint32_t(hex_field(sf[i], i < P::kMaxTargets ? "MIP Count / LOD" : "Surface Min LOD")), first = uint32_t(hex_field(sf[i], "Minimum Array Element"));
                if (i < P::kMaxTargets) { written(lod, first, whole); continue; }
                const uint32_t last = lod + uint32_t(hex_field(sf[i], "MIP Count / LOD")), layers = uint32_t(hex_field(sf[i], "Depth")) + 1;
                for (uint32_t m = lod; m <= last; ++m)
                    for (uint32_t k = first; k < first + layers; ++k) need(at(m, k).depth, "read of unresolved depth", m, k), ++reads;
            }
        }
    }
};

// Random work on the levels and layers of depth textures: every reader sees right texels, every depth test a right buffer
void test_hiz(sim::Sim& s, FbDev* fb) {
    section("hierarchical depth");
    g_fb = fb;
    Device& d = dev(fb);
    using T = abi::PipeTexTarget;
    using F = abi::PipeFmt;
    std::mt19937 rng(5);
    auto rnd = [&](uint32_t n) { return uint32_t(rng() % n); };
    P::State st;
    const S::Module vm = draw_vs(), fm = draw_fs();
    st.vs = fb->pipe_shader_create(fb, vm), st.fs = fb->pipe_shader_create(fb, fm), st.vs_ir = &vm, st.fs_ir = &fm;
    CHECK(st.vs && st.fs);
    float one[8] = {1, 1, 1, 1, 0, 0, 0, 0};
    for (uint32_t k = 0; k < 2; ++k) st.cb[k][0].cpu = reinterpret_cast<const uint8_t*>(one), st.cb[k][0].bytes = sizeof(one);
    st.vb[0].mem = {60u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, F::kR32G32B32A32Float, 16}, st.nattrib = 2;
    const P::Texture col = native_tex(fb, F::kR8G8B8A8Unorm, T::k2D, 300, 300, 1, 1, 64u << 20), plain = native_tex(fb, F::kR8G8B8A8Unorm, T::k2D, 16, 16, 1, 1, 80u << 20);
    st.ncolor = 1, st.color[0] = level_of(col, 0, 0), st.vp = {0, 0, 50, 30, 0, 1}, st.tex[1][0].tex = plain;
    P::Draw dr;
    dr.count = 3, dr.instances = 1;
    std::vector<uint8_t> data(1 << 20, 7);
    uint32_t total[6] = {};
    const size_t kept = d.r3d->hiz.size();
    for (F f : {F::kZ24UnormS8Uint, F::kZ32Float, F::kZ16Unorm, F::kZ32FloatS8X24Uint}) {
        const P::Texture t = native_tex(fb, f, T::k2DArray, 203, 117, 4, 4, 72u << 20);
        const uint32_t texel = P::fmt_info(f).bytes;
        HizModel m(s, t, d.scanout.gtt, t.mem.size - hiz_size(d, t));
        CHECK(hiz_size(d, t));
        for (uint32_t i = 0; i < 400 && m.bad < 10; ++i) {
            const uint32_t l = rnd(t.levels), k = rnd(t.depth), w = minify(t.width, l), h = minify(t.height, l), what = rnd(12);
            const size_t b0 = s.rcs.batches.size();
            bool ok = true, whole = false, write = false;
            P::State x = st;
            x.zs = level_of(t, l, k, rnd(4) ? 1 : t.depth - k);
            P::Clear c;
            c.mask = abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = float(rnd(3)) * 0.5f, c.stencil = 9;
            if (rnd(2) && P::fmt_has_stencil(f)) c.mask |= abi::kPipeClearStencil;
            switch (what) {
            case 0: case 1: x.ds.depth_test = true, x.ds.depth_write = what == 0, x.ds.depth_func = abi::PipeCompare::kLess, ok = fb->pipe_draw(fb, x, dr); break;
            case 2: case 3: ok = fb->pipe_clear(fb, x, c), whole = true; break;
            case 4: x.scissor_en = true, x.scissor = {1, 1, 5, 5}, ok = fb->pipe_clear(fb, x, c); break;
            case 5: case 6: // sampled
                x.zs = P::Surface{}, x.tex[1][0].tex = t, x.tex[1][0].tex.base_level = l, x.tex[1][0].tex.max_level = l + rnd(t.levels - l);
                x.tex[1][0].tex.first_layer = k, x.tex[1][0].tex.layers = 1 + rnd(t.depth - k), x.tex[1][0].tex.stencil = P::fmt_has_stencil(f) && !rnd(4);
                ok = fb->pipe_draw(fb, x, dr);
                break;
            case 7: ok = fb->pipe_tex_read(fb, t, l, k, 0, 0, w, h, data.data()); break;
            case 8: write = true, whole = rnd(2), ok = fb->pipe_tex_write(fb, t, l, k, 0, 0, whole ? w : 4, whole ? h : 4, data.data()); break;
            case 9: whole = write = rnd(2), ok = fb->pipe_tex_copy(fb, t, l, k, {0, 0, w, h}, 0, 90u << 20, w * texel, !write); break;
            case 10: { // between levels or layers
                const uint32_t l2 = rnd(t.levels), k2 = rnd(t.depth);
                if (l2 == l && k2 == k) break;
                whole = true, ok = fb->pipe_blit(fb, level_of(t, l, k), {0, 0, w, h}, level_of(t, l2, k2), {0, 0, minify(t.width, l2), minify(t.height, l2)}, abi::PipeFilter::kNearest, false, false);
                break;
            }
            case 11: CHECK(fb->hw_set(fb, "hiz", 3, rnd(3) != 0)); break;
            }
            CHECK(ok);
            const std::string u = decode_since(s, b0);
            CHECK_EQ(count(u, "unknown instruction"), 0u);
            const uint32_t seen = m.writes;
            m.follow(u, whole);
            if (write && m.writes == seen) m.written(l, k, whole); // stored by the command streamer
        }
        CHECK_EQ(m.bad, 0u);
        const uint32_t n[] = {m.clears, m.resolves, m.ambiguates, m.draws, m.reads, m.writes};
        for (uint32_t i = 0; i < 6; ++i) total[i] += n[i];
        CHECK(fb->hw_set(fb, "hiz", 3, 1));
        fb->hw_vram_free(fb, t.mem.vram, t.mem.size);
        CHECK_EQ(d.r3d->hiz.size(), kept);
    }
    printf("  %u clears, %u resolves, %u ambiguates, %u depth tests, %u reads, %u writes\n", total[0], total[1], total[2], total[3], total[4], total[5]);
    for (uint32_t n : total) CHECK(n > 50);
    { // the usual frame: one clear of depth and stencil, and draws without any other operation
        const P::Texture t = native_tex(fb, F::kZ24UnormS8Uint, T::k2D, 300, 300, 1, 1, 72u << 20);
        P::State x = st;
        x.zs = level_of(t, 0, 0), x.ds.depth_test = x.ds.depth_write = true;
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks, c.depth = 1, c.stencil = 0x5a;
        for (uint32_t frame = 0; frame < 2; ++frame) {
            const size_t b0 = s.rcs.batches.size();
            CHECK(fb->pipe_clear(fb, x, c) && fb->pipe_draw(fb, x, dr) && fb->pipe_draw(fb, x, dr));
            const std::string u = decode_since(s, b0);
            CHECK_EQ(s.rcs.batches.size() - b0, 2u);
            CHECK_EQ(count(u, "3DPRIMITIVE"), 2u);
            const size_t op = u.find("3DSTATE_WM_HZ_OP");
            CHECK(field(u, "Depth Buffer Clear Enable", op) == "true" && field(u, "Stencil Buffer Clear Enable", op) == "true");
            CHECK_EQ(hex_field(u, "Stencil Clear Value", op), 0x5au);
            CHECK_EQ(hex_field(u, "Sample Mask", op), 0xffffu);
        }
        fb->hw_vram_free(fb, t.mem.vram, t.mem.size);
    }
    for (T target : {T::k1D, T::k1DArray}) { // depth is tiled, the sampler needs the pitch of it also in one dimension
        const P::Texture t = native_tex(fb, F::kZ32Float, target, 300, 1, target == T::k1D ? 1 : 5, 3, 72u << 20);
        P::State x = st;
        x.zs = level_of(t, 0, 0), x.ds.depth_test = x.ds.depth_write = true;
        size_t b0 = s.rcs.batches.size();
        CHECK(fb->pipe_draw(fb, x, dr));
        const std::string z = decode_since(s, b0);
        const uint64_t pitch = hex_field(z, "Surface Pitch", z.rfind("3DSTATE_DEPTH_BUFFER"));
        x.zs = P::Surface{}, x.tex[1][0].tex = t, b0 = s.rcs.batches.size();
        CHECK(fb->pipe_draw(fb, x, dr));
        uint32_t found = 0;
        for (const std::string& f : ps_surfaces(s, decode_since(s, b0), 0))
            if (hex_field(f, "Surface Base Address") == d.scanout.gtt + t.mem.vram && has_str(f, "YMAJOR")) found += hex_field(f, "Surface Pitch") == pitch;
        CHECK(pitch >= 127 && found == 1);
        fb->hw_vram_free(fb, t.mem.vram, t.mem.size);
    }
    for (F f : {F::kR8G8B8A8Unorm, F::kR8G8B8A8Uint}) { // antialiased lines are not allowed with integer targets
        P::State x = st;
        x.color[0] = level_of(native_tex(fb, f, T::k2D, 300, 300, 1, 1, 64u << 20), 0, 0), x.rs.flags |= abi::kPipeRsLineSmooth;
        const size_t b0 = s.rcs.batches.size();
        CHECK(fb->pipe_draw(fb, x, dr));
        const std::string u = decode_since(s, b0);
        CHECK(field(u, "Antialiasing Enable", u.rfind("3DSTATE_RASTER")) == (f == F::kR8G8B8A8Unorm ? "true" : "false"));
    }
    fb->pipe_shader_destroy(fb, st.vs), fb->pipe_shader_destroy(fb, st.fs);
    CHECK(s.rcs.errors.empty());
}

#if __has_include("drivers/intel-xe/tiles.cc")
// Colour buffers of windows in Y tiles: 2D operations, rows for the CPU, drawing without a copy, and the display
void test_color_tiles(sim::Sim& s, FbDev* fb) {
    section("window buffers in Y tiles");
    g_fb = fb;
    Device& d = dev(fb);
    using F = abi::PipeFmt;
    CHECK(fb->color_layout && fb->color_show && fb->color_2d && fb->color_cpu_begin && fb->color_cpu_end);
    if (!fb->color_layout) return;
    auto buffer = [&](F f, uint32_t w, uint32_t h, uint32_t use, uint64_t at) {
        ColorSurf c;
        c.fmt = f, c.width = w, c.height = h, c.use = use;
        CHECK(fb->color_layout(fb, c));
        c.vram_off = at;
        uint32_t o[5];
        CHECK(isl_ref_init(0, P::fmt_info(f).bytes, 0, 2, w, h, 1, 1, 1, o));
        CHECK_EQ(c.pitch, o[0]);
        CHECK_EQ(c.bytes, uint64_t{c.pitch} * ((h + 31) / 32 * 32));
        CHECK_EQ(c.tiling, kTilesY);
        return c;
    };
    ColorSurf bad;
    bad.fmt = F::kR16G16B16A16Float, bad.width = bad.height = 64, bad.use = abi::kTexUseTarget | abi::kTexUseScanout;
    CHECK(!fb->color_layout(fb, bad));
    auto at = [&](const ColorSurf& c, uint32_t x, uint32_t y) { // byte x of row y
        const uint64_t off = c.tiling ? uint64_t{y / 32} * c.pitch * 32 + x / 128 * 4096 + x % 128 / 16 * 512 + y % 32 * 16 + x % 16 : uint64_t{y} * c.pitch + x;
        return s.lmem + d.scanout.lmem + c.vram_off + off;
    };
    std::mt19937 rng(7);
    auto up_to = [&](uint32_t n) { return static_cast<uint32_t>(rng() % (n + 1)); };
    for (uint32_t i = 0; i < 240; ++i) {
        constexpr F kFmts[] = {F::kR8Unorm, F::kB5G6R5Unorm, F::kB8G8R8A8Unorm, F::kR16G16B16A16Float, F::kR32G32B32A32Float};
        const F f = kFmts[i % 5];
        const uint32_t n = P::fmt_info(f).bytes, w = 70 + up_to(90), h = 40 + up_to(60);
        ColorSurf a = buffer(f, w, h, abi::kTexUseTarget, 64u << 20), b = a;
        b.vram_off = 66u << 20;
        if (i % 3 == 0) b.tiling = 0;
        std::vector<uint8_t> ma(size_t{w} * h * n), mb(ma.size());
        auto each = [&](auto fn) {
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w * n; ++x) fn(x, y, size_t{y} * w * n + x);
        };
        each([&](uint32_t x, uint32_t y, size_t k) { *at(a, x, y) = ma[k] = uint8_t(rng()), *at(b, x, y) = mb[k] = uint8_t(rng()); });
        const uint32_t rw = 1 + up_to(w - 12), rh = 1 + up_to(h - 12), x = up_to(w - rw), y = up_to(h - rh), sx = up_to(w - rw), sy = up_to(h - rh);
        ColorOp op;
        op.bytes = n, op.dst = &a, op.x = x, op.y = y, op.w = rw, op.h = rh;
        const uint32_t kind = i / 5 % 4;
        bool done = false;
        if (kind == 0) {
            op.pixel = rng();
            CHECK_EQ(done = fb->color_2d(fb, op), n <= 4);
            if (done) for (uint32_t r = 0; r < rh; ++r) for (uint32_t k = 0; k < rw * n; ++k) ma[((y + r) * w + x) * n + k] = uint8_t(op.pixel >> 8 * (k % n));
        } else if (kind < 3) { // from the other buffer, or within this one
            const bool self = kind == 2;
            op.kind = ColorOpKind::kCopy, op.src = self ? &a : &b, op.sx = sx, op.sy = sy;
            const bool same_rows = self && y == sy && x < sx + rw && sx < x + rw;
            CHECK_EQ(done = fb->color_2d(fb, op), !same_rows);
            const std::vector<uint8_t> from = self ? ma : mb;
            if (done) for (uint32_t r = 0; r < rh; ++r) memcpy(&ma[((y + r) * w + x) * n], &from[((sy + r) * w + sx) * n], rw * n);
        } else {
            const P::Rect r{x, y, rw, rh};
            CpuRows rows;
            const bool keep = i & 1;
            CHECK(done = fb->color_cpu_begin(fb, a, r, keep, rows));
            for (uint32_t v = 0; done && v < rh; ++v)
                for (uint32_t k = 0; k < rw * n; ++k) {
                    uint8_t& px = rows.at[size_t{v} * rows.pitch + k];
                    uint8_t& m = ma[((y + v) * w + x) * n + k];
                    if (keep) CHECK(px == m);
                    if (!keep || k % 3 == 0) px = m = uint8_t(rng());
                }
            if (done) fb->color_cpu_end(fb, a, r, true);
        }
        CHECK(gpu_idle(d));
        bool ok = true;
        each([&](uint32_t bx, uint32_t by, size_t k) { ok &= *at(a, bx, by) == ma[k] && *at(b, bx, by) == mb[k]; });
        CHECK(ok);
        if (!ok) printf("  case %u kind %u bytes %u\n", i, kind, n);
    }
    { // blits within the same rows go through other memory
        const ColorSurf a = buffer(F::kB8G8R8A8Unorm, 200, 80, abi::kTexUseTarget, 64u << 20);
        P::Surface z;
        z.mem = {a.vram_off, a.bytes}, z.fmt = a.fmt, z.width = a.width, z.height = a.height, z.pitch = a.pitch, z.tiling = a.tiling;
        std::vector<uint8_t> m(800 * 80);
        for (uint32_t i = 0; i < m.size(); ++i) *at(a, i % 800, i / 800) = m[i] = uint8_t(rng());
        CHECK(fb->pipe_blit(fb, z, {11, 5, 150, 60}, z, {3, 5, 150, 60}, abi::PipeFilter::kNearest, false, false));
        CHECK(gpu_idle(d));
        for (uint32_t y = 5; y < 65; ++y) memmove(&m[y * 800 + 44], &m[y * 800 + 12], 600);
        bool ok = true;
        for (uint32_t i = 0; i < m.size(); ++i) ok &= *at(a, i % 800, i / 800) == m[i];
        CHECK(ok);
    }
    { // a target is drawn and sampled where it is
        const ColorSurf a = buffer(F::kB8G8R8A8Unorm, 640, 480, abi::kTexUseTarget, 64u << 20);
        P::State st;
        const S::Module vm = draw_vs(), fm = draw_fs();
        st.vs = fb->pipe_shader_create(fb, vm), st.fs = fb->pipe_shader_create(fb, fm), st.vs_ir = &vm, st.fs_ir = &fm;
        float one[8] = {1, 1, 1, 1, 0, 0, 0, 0};
        for (uint32_t k = 0; k < 2; ++k) st.cb[k][0].cpu = reinterpret_cast<const uint8_t*>(one), st.cb[k][0].bytes = sizeof(one);
        st.vb[0].mem = {60u << 20, 4096}, st.vb[0].stride = 32;
        st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, F::kR32G32B32A32Float, 16}, st.nattrib = 2;
        st.ncolor = 1;
        P::Surface& z = st.color[0];
        z.mem = {a.vram_off, a.bytes}, z.fmt = a.fmt, z.width = a.width, z.height = a.height, z.pitch = a.pitch, z.tiling = a.tiling;
        st.vp = {0, 0, 640, 480, 0, 1};
        P::Texture& t = st.tex[1][0].tex;
        t.mem = {70u << 20, a.bytes}, t.fmt = a.fmt, t.width = a.width, t.height = a.height, t.pitch = a.pitch, t.tiling = a.tiling;
        P::Draw dr;
        dr.count = 3, dr.instances = 1;
        CHECK(gpu_idle(d));
        const size_t shadows = d.r3d->shadows.size(), b0 = s.rcs.batches.size();
        CHECK(fb->pipe_draw(fb, st, dr));
        uint32_t n = 0;
        const std::string text = decode_since(s, b0, &n);
        const auto sf = ps_surfaces(s, text, 0);
        CHECK_EQ(s.rcs.batches.size() - b0, 1u);
        CHECK_EQ(d.r3d->shadows.size(), shadows);
        CHECK(sf.size() > P::kMaxTargets && has_str(sf[0], "YMAJOR") && has_str(sf[P::kMaxTargets], "YMAJOR"));
        CHECK(sf.size() > P::kMaxTargets && hex_field(sf[0], "Surface Base Address") == d.scanout.gtt + a.vram_off);
        CHECK(sf.size() > P::kMaxTargets && hex_field(sf[P::kMaxTargets], "Surface Base Address") == d.scanout.gtt + (70u << 20));
        CHECK(sf.size() > P::kMaxTargets && hex_field(sf[0], "Surface Pitch") == a.pitch - 1);
        fb->pipe_shader_destroy(fb, st.vs), fb->pipe_shader_destroy(fb, st.fs);
    }
    { // flips between the layouts
        const ColorSurf a = buffer(F::kB8G8R8A8Unorm, fb->width, fb->height, abi::kTexUseTarget | abi::kTexUseScanout, 64u << 20);
        CHECK(a.shows);
        const uint32_t linear_wm = s.last_write(0x70240);
        CHECK(fb->color_show(fb, a, true));
        CHECK_EQ(s.last_write(0x70188), a.pitch / 128);
        CHECK_EQ(s.last_write(0x70180), 1u << 31 | 4u << 24 | 4u << 10);
        CHECK_EQ(s.last_write(0x7019c), uint32_t(d.scanout.gtt + a.vram_off));
        // level 0 by the rules for Y tiles: whole groups of four lines
        const ModeTiming& m = disp(d).mode;
        const double us = disp(d).mem_latency_us[0] + disp(d).sagv_block_us, line = m.htotal * 1000.0 / m.clock;
        const double per_line = (std::ceil(m.hdisplay * 4 * 4 / 512.0) + 1) / 4, lines = std::max(std::ceil(us / line), 4.0);
        const uint32_t wm = s.last_write(0x70240);
        CHECK(wm >> 31);
        CHECK_EQ(wm & 0x1fff, uint32_t(std::ceil(lines * per_line)) + 1);
        CHECK_EQ(wm >> 14 & 0x1fff, uint32_t(lines));
        const size_t writes = s.trace.size();
        CHECK(fb->color_show(fb, a, false));
        CHECK_EQ(s.trace.size() - writes, 1u); // the same layout: only the address
        CHECK(fb->hw_set_scanout(fb, 0, true));
        CHECK_EQ(s.last_write(0x70188), fb->pitch / 64);
        CHECK_EQ(s.last_write(0x70180), 1u << 31 | 4u << 24);
        CHECK_EQ(s.last_write(0x70240), linear_wm);
        ColorSurf small = a;
        small.width -= 8;
        CHECK(!fb->color_show(fb, small, true));
    }
    CHECK(s.eng.errors.empty() && s.rcs.errors.empty());
}
#endif
