// GL_ARB_gpu_shader_fp64 and GL_ARB_vertex_attrib_64bit: expressions as constants and at run time against the host,
// memory layouts, uniforms, varyings, attributes, transform feedback and errors
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <functional>
#include <map>

using V = std::vector<double>;
static const char* kFp64 = "#version 430\n#extension GL_ARB_gpu_shader_fp64 : require\n#extension GL_ARB_gpu_shader5 : require\n";

struct Mem {
    const Program* p;
    std::vector<uint32_t> words[16], shared = std::vector<uint32_t>(4096);
    static void call(void* user, const interp::MemReq& r) {
        Mem& m = *static_cast<Mem*>(user);
        for (uint32_t l = 0; l < 4; ++l) {
            if (!(r.lanes >> l & 1)) continue;
            auto& w = r.op == Op::kLdS || r.op == Op::kStS ? m.shared : m.words[r.unit & 15];
            const uint32_t at = r.src[0]->v[0][l] / 4;
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(r.mask >> c & 1)) continue;
                if (r.op == Op::kLdG || r.op == Op::kLdS) r.dst->v[c][l] = at + c < w.size() ? w[at + c] : 0xdeadbeef;
                else if ((r.op == Op::kStG || r.op == Op::kStS) && at + c < w.size()) w[at + c] = r.src[1]->v[c][l];
            }
        }
    }
};

static Options fp64_options(bool on = true) {
    Options o;
    o.max_version = 460, o.fp64 = o.vertex_attrib_64bit = on, o.gpu_shader5 = o.separate = o.compute = o.tessellation = o.storage_buffers = o.uniform_blocks = true;
    for (uint32_t& n : o.max_storage_blocks) n = 8;
    o.max_combined_storage_blocks = 24, o.max_storage_bindings = 16, o.max_storage_block_size = 1u << 27, o.max_shader_outputs = 16;
    for (uint32_t& n : o.max_group_count) n = 65535;
    for (uint32_t& n : o.max_group_size) n = 1024;
    o.max_group_invocations = 1024, o.max_shared_bytes = 32768, o.max_compute_texture_units = 16;
    return o;
}

static bool build_compute(const std::string& src, Program& p, std::string* log = nullptr) {
    const Options o = fp64_options();
    Shader sh;
    const bool c = compile(Stage::kCompute, src.data(), src.size(), o, sh), ok = c && link_compute(sh, p);
    if (log) *log = c ? L(p.log) : L(sh.log);
    return ok;
}

static double at_double(const std::vector<uint32_t>& w, size_t byte) { return byte / 4 + 1 < w.size() ? get_double(&w[byte / 4]) : NAN; }
static int sbuf_slot(const Program& p, const char* name) {
    for (const auto& s : p.storage)
        if (!strcmp(p.str(s.name), name)) return s.slot[0];
    return -1;
}
// Of an array of structures in a storage block only the first element is listed, with its stride
static const Uniform* var_of(const Program& p, const gpu::Vec<Uniform>& list, const char* name) {
    static Uniform r[8];
    static uint32_t n;
    std::string first = name;
    const size_t at = first.find('[');
    const uint32_t k = at == std::string::npos ? 0 : static_cast<uint32_t>(first[at + 1] - '0');
    for (const Uniform& u : list)
        if (first == p.str(u.name)) return &u;
    if (k) first[at + 1] = '0';
    for (const Uniform& u : list)
        if (k && first == p.str(u.name) && u.top_stride) {
            Uniform& x = r[n++ % 8];
            x = u, x.block_offset += k * u.top_stride;
            return &x;
        }
    return nullptr;
}

static void run_module(const Program& p, Mem& mem, const std::vector<std::vector<uint32_t>>& blocks = {}) {
    interp::Program* ip = interp::create(p.vs);
    interp::Machine mc;
    if (!ip || !mc.bind(ip)) { CHECK(false, "interpreter refuses the module"); return; }
    mc.set_cbuf(0, reinterpret_cast<const uint8_t*>(p.defaults[0].data()), p.defaults[0].size() * 4);
    for (size_t k = 0; k < blocks.size() && k < p.blocks.size(); ++k) mc.set_cbuf(p.blocks[k].cbuf[0], reinterpret_cast<const uint8_t*>(blocks[k].data()), blocks[k].size() * 4);
    mc.set_mem(Mem::call, &mem);
    mc.run(1, false);
    interp::destroy(ip);
}

static const double kA[4] = {1.5, -2.25, 3.0, 1e10 + 0.1}, kB[4] = {0.3, 7.0, -1.25, 2.5}, kC[4] = {0.1, 1e-3, 123456789.125, -0.7};
static const double kM[16] = {2, 0.5, -1, 0.25, 1, 3, 0.125, -0.5, 0.1, -2, 4, 1.5, 0.3, 0.7, -0.9, 5};
static const int kI[4] = {3, -7, 2147483647, 0};
static const uint32_t kU[4] = {5, 4000000000u, 0, 77};
static const float kF[4] = {0.1f, -3.5f, 1e20f, 7.0f};
static double M(int c, int r) { return kM[c * 4 + r]; }

struct Expr {
    const char* type; // double, dvecN, ...; results of other types are converted
    const char* expr;
    V expect;
    double ulp = 0;
};

static std::vector<Expr> exprs() {
    auto map4 = [](int n, auto f) { V v; for (int k = 0; k < n; ++k) v.push_back(f(k)); return v; };
    auto a = [](int k) { return kA[k]; };
    auto b = [](int k) { return kB[k]; };
    auto c = [](int k) { return kC[k]; };
    auto dot = [](const double* x, const double* y, int n) { double s = x[0] * y[0]; for (int k = 1; k < n; ++k) s = x[k] * y[k] + s; return s; };
    std::vector<Expr> e;
    e.push_back({"dvec4", "a + b", map4(4, [&](int k) { return a(k) + b(k); })});
    e.push_back({"dvec3", "a.wyx - b.zzy", V{a(3) - b(2), a(1) - b(2), a(0) - b(1)}});
    e.push_back({"dvec4", "a * b.x", map4(4, [&](int k) { return a(k) * b(0); })});
    e.push_back({"dvec4", "c.y / a", map4(4, [&](int k) { return c(1) / a(k); }), 2.5});
    e.push_back({"dvec2", "a.wx * b.yw + c.zy", V{a(3) * b(1) + c(2), a(0) * b(3) + c(1)}});
    e.push_back({"double", "-a.y", V{-a(1)}});
    e.push_back({"dvec4", "-abs(-a.wzyx)", V{-fabs(a(3)), -fabs(a(2)), -fabs(a(1)), -fabs(a(0))}});
    e.push_back({"dvec4", "sqrt(abs(a))", map4(4, [&](int k) { return sqrt(fabs(a(k))); }), 2.5});
    e.push_back({"dvec3", "inversesqrt(abs(a.xyw))", V{1 / sqrt(a(0)), 1 / sqrt(-a(1)), 1 / sqrt(a(3))}, 4});
    e.push_back({"dvec4", "sign(a) + sign(dvec4(0.0lf))", map4(4, [&](int k) { return a(k) > 0 ? 1.0 : -1.0; })});
    e.push_back({"dvec4", "floor(a)", map4(4, [&](int k) { return floor(a(k)); })});
    e.push_back({"dvec4", "ceil(a)", map4(4, [&](int k) { return ceil(a(k)); })});
    e.push_back({"dvec4", "trunc(a)", map4(4, [&](int k) { return trunc(a(k)); })});
    e.push_back({"dvec4", "roundEven(a)", map4(4, [&](int k) { return nearbyint(a(k)); })});
    e.push_back({"dvec4", "fract(a)", map4(4, [&](int k) { return a(k) - floor(a(k)); })});
    e.push_back({"dvec3", "mod(a.xyz, b.yzy)", V{a(0) - b(1) * floor(a(0) / b(1)), a(1) - b(2) * floor(a(1) / b(2)), a(2) - b(1) * floor(a(2) / b(1))}});
    e.push_back({"dvec2", "mod(a.xy, 2.0lf)", V{1.5, 1.75}});
    e.push_back({"dvec4", "min(a, b)", map4(4, [&](int k) { return fmin(a(k), b(k)); })});
    e.push_back({"dvec4", "max(a, 2.0lf)", map4(4, [&](int k) { return fmax(a(k), 2); })});
    e.push_back({"dvec4", "clamp(a, -1.0lf, 2.0lf)", map4(4, [&](int k) { return fmin(fmax(a(k), -1), 2); })});
    e.push_back({"dvec4", "mix(a, b, 0.25lf)", map4(4, [&](int k) { return (b(k) - a(k)) * 0.25 + a(k); })});
    e.push_back({"dvec4", "mix(a, b, bvec4(true, false, false, true))", V{b(0), a(1), a(2), b(3)}});
    e.push_back({"dvec4", "mix(a, b, greaterThan(a, b))", map4(4, [&](int k) { return a(k) > b(k) ? b(k) : a(k); })});
    e.push_back({"dvec4", "step(b, a)", map4(4, [&](int k) { return a(k) < b(k) ? 0.0 : 1.0; })});
    e.push_back({"dvec3", "step(1.0lf, a.xyw)", V{1, 0, 1}});
    auto ss = [](double lo, double hi, double x) { const double t = fmin(fmax((x - lo) / (hi - lo), 0), 1); return t * t * (3 - 2 * t); };
    e.push_back({"dvec3", "smoothstep(dvec3(0.0lf), dvec3(4.0lf), a.xyz)", V{ss(0, 4, a(0)), ss(0, 4, a(1)), ss(0, 4, a(2))}, 8});
    e.push_back({"dvec4", "dvec4(isnan(dvec2(a.x, 0.0lf / c.y)), isinf(dvec2(a.x, a.y)))", V{0, 0, 0, 0}});
    e.push_back({"dvec2", "dvec2(isinf(a.xy * 1e308lf * 1e10lf))", V{1, 1}});
    e.push_back({"double", "length(a.xyz)", V{sqrt(dot(kA, kA, 3))}, 2.5});
    e.push_back({"double", "length(a.y)", V{2.25}});
    e.push_back({"double", "distance(a.xy, b.xy)", V{sqrt((a(0) - b(0)) * (a(0) - b(0)) + (a(1) - b(1)) * (a(1) - b(1)))}, 3});
    e.push_back({"double", "dot(a, b)", V{dot(kA, kB, 4)}, 2});
    e.push_back({"dvec3", "cross(a.xyz, b.xyz)", V{a(1) * b(2) - b(1) * a(2), a(2) * b(0) - b(2) * a(0), a(0) * b(1) - b(0) * a(1)}, 2});
    const double n3 = sqrt(dot(kA, kA, 3));
    e.push_back({"dvec3", "normalize(a.xyz)", V{a(0) / n3, a(1) / n3, a(2) / n3}, 6});
    e.push_back({"dvec3", "faceforward(a.xyz, b.xyz, b.xyz)", V{-a(0), -a(1), -a(2)}});
    const double rd = 2 * dot(kB, kA, 3);
    e.push_back({"dvec3", "reflect(a.xyz, b.xyz)", V{a(0) - rd * b(0), a(1) - rd * b(1), a(2) - rd * b(2)}, 8});
    e.push_back({"dvec2", "refract(dvec2(0.0lf, -1.0lf), dvec2(0.0lf, 1.0lf), 0.5lf)", V{0, -1}});
    e.push_back({"dvec2", "refract(dvec2(0.8lf, -0.6lf), dvec2(0.0lf, 1.0lf), 2.0lf)", V{0, 0}});
    e.push_back({"dvec4", "fma(a, b, c)", map4(4, [&](int k) { return a(k) * b(k) + c(k); }), 1});
    e.push_back({"dvec3", "ldexp(a.xyz, i.xyx)", V{12, ldexp(a(1), -7), 24}});
    e.push_back({"dvec4", "ldexp(dvec4(1.0lf, 1.0lf, -3.0lf, 0.0lf), ivec4(1023, -1022, 2000, 5))", V{0x1p1023, 0x1p-1022, -INFINITY, 0}});
    e.push_back({"double", "packDouble2x32(uvec2(0x9999999Au, 0x3FB99999u))", V{0.1}});
    e.push_back({"dvec2", "dvec2(unpackDouble2x32(c.x))", V{double(0x9999999Au), double(0x3FB99999u)}});
    e.push_back({"double", "packDouble2x32(unpackDouble2x32(-a.w))", V{-a(3)}});
    e.push_back({"double", "dot(dvec4(lessThan(a, b)), dvec4(1, 2, 4, 8))", V{2}});
    e.push_back({"double", "dot(dvec4(lessThanEqual(a, b)), dvec4(1, 2, 4, 8))", V{2}});
    e.push_back({"double", "dot(dvec4(greaterThan(a, b)), dvec4(1, 2, 4, 8))", V{13}});
    e.push_back({"double", "dot(dvec4(greaterThanEqual(a, a.xxxx)), dvec4(1, 2, 4, 8))", V{13}});
    e.push_back({"double", "dot(dvec4(equal(a, a.xzzw)), dvec4(1, 2, 4, 8))", V{13}});
    e.push_back({"double", "dot(dvec4(notEqual(a, a.xzzw)), dvec4(1, 2, 4, 8))", V{2}});
    e.push_back({"double", "dot(dvec4(a.x < a.y, a.x > a.y, a.x <= a.x, a.w >= a.z), dvec4(1, 2, 4, 8))", V{14}});
    e.push_back({"double", "dot(dvec4(a == a, a != a, a.xyz == a.xyw, -a.zw != -a.zw), dvec4(1, 2, 4, 8))", V{1}});
    // conversions
    e.push_back({"dvec4", "dvec4(i)", map4(4, [&](int k) { return double(kI[k]); })});
    e.push_back({"dvec4", "dvec4(u)", map4(4, [&](int k) { return double(kU[k]); })});
    e.push_back({"dvec4", "dvec4(f)", map4(4, [&](int k) { return double(kF[k]); })});
    e.push_back({"dvec4", "dvec4(bvec4(i))", V{1, 1, 1, 0}});
    e.push_back({"dvec4", "dvec4(vec4(a))", map4(4, [&](int k) { return double(float(a(k))); })});
    e.push_back({"dvec3", "dvec3(ivec3(a.xyz))", V{1, -2, 3}});
    e.push_back({"dvec3", "dvec3(uvec3(a.zzx))", V{3, 3, 1}});
    e.push_back({"dvec4", "dvec4(bvec4(a.xy, 0.0lf, a.w))", V{1, 1, 0, 1}});
    e.push_back({"dvec4", "i + a", map4(4, [&](int k) { return double(kI[k]) + a(k); })});
    e.push_back({"dvec4", "a * f", map4(4, [&](int k) { return a(k) * double(kF[k]); })});
    e.push_back({"dvec4", "a - u.wwww", map4(4, [&](int k) { return a(k) - 77; })});
    e.push_back({"double", "1 / 3.0lf", V{1 / 3.0}, 1});
    e.push_back({"double", "0.1 + 0.2lf", V{double(0.1f) + 0.2}});
    e.push_back({"double", "true ? a.y : 1.0lf", V{a(1)}});
    e.push_back({"dvec3", "a.x > 1.0lf ? a.xyz : b.wzy", V{a(0), a(1), a(2)}});
    // constructors
    e.push_back({"dvec4", "dvec4(a.zw, f.x, i.y)", V{a(2), a(3), double(kF[0]), -7}});
    e.push_back({"dvec4", "dvec4(a.x, b.yzw)", V{a(0), b(1), b(2), b(3)}});
    e.push_back({"dvec4", "dvec4(a.w)", V{a(3), a(3), a(3), a(3)}});
    e.push_back({"dvec3", "dvec3(m)", V{M(0, 0), M(0, 1), M(0, 2)}});
    e.push_back({"dvec4", "dvec4(dmat2(m))", V{M(0, 0), M(0, 1), M(1, 0), M(1, 1)}});
    e.push_back({"dmat3", "dmat3(a.y)", V{a(1), 0, 0, 0, a(1), 0, 0, 0, a(1)}});
    e.push_back({"dmat3x4", "dmat3x4(a.y)", V{a(1), 0, 0, 0, 0, a(1), 0, 0, 0, 0, a(1), 0}});
    e.push_back({"dmat4x3", "dmat4x3(a.x)", V{a(0), 0, 0, 0, a(0), 0, 0, 0, a(0), 0, 0, 0}});
    e.push_back({"dmat4", "dmat4(dmat2x3(m))", V{M(0, 0), M(0, 1), M(0, 2), 0, M(1, 0), M(1, 1), M(1, 2), 0, 0, 0, 1, 0, 0, 0, 0, 1}});
    e.push_back({"dmat4", "dmat4(dmat3x4(m))", V{M(0, 0), M(0, 1), M(0, 2), M(0, 3), M(1, 0), M(1, 1), M(1, 2), M(1, 3), M(2, 0), M(2, 1), M(2, 2), M(2, 3), 0, 0, 0, 1}});
    e.push_back({"dmat2x3", "dmat2x3(a.xy, b, 7)", V{a(0), a(1), b(0), b(1), b(2), b(3)}});
    e.back().expr = "dmat2x3(a.xy, b)";
    e.push_back({"dmat2", "dmat2(mat2(1.5, 2.5, 3.5, 0.1))", V{1.5, 2.5, 3.5, double(0.1f)}});
    e.push_back({"dmat3x2", "dmat3x2(a, b.wx)", V{a(0), a(1), a(2), a(3), b(3), b(0)}});
    // matrices
    auto prod = [&](int cols, int inner, int rows) {
        V v;
        for (int x = 0; x < cols; ++x)
            for (int y = 0; y < rows; ++y) {
                double s = 0;
                for (int k = 0; k < inner; ++k) s += M(k, y) * M(x, k);
                v.push_back(s);
            }
        return v;
    };
    e.push_back({"dmat4", "m * m", prod(4, 4, 4), 64});
    e.push_back({"dmat2x3", "dmat4x3(m) * dmat2x4(m)", prod(2, 4, 3), 64});
    e.push_back({"dmat4x2", "dmat3x2(m) * dmat4x3(m)", prod(4, 3, 2), 64});
    {
        V v, w, x;
        for (int r = 0; r < 4; ++r) { double s = 0, t = 0; for (int k = 0; k < 4; ++k) s += M(k, r) * a(k), t += M(r, k) * a(k); v.push_back(s), w.push_back(t); }
        for (int r = 0; r < 3; ++r) { double s = 0; for (int k = 0; k < 2; ++k) s += M(k, r) * a(k); x.push_back(s); }
        e.push_back({"dvec4", "m * a", v, 64});
        e.push_back({"dvec4", "a * m", w, 64});
        e.push_back({"dvec3", "dmat2x3(m) * a.xy", x, 64});
    }
    e.push_back({"dmat4", "m + m * 0.5lf", map4(16, [&](int k) { return kM[k] + kM[k] * 0.5; })});
    e.push_back({"dmat4", "1.0lf - m", map4(16, [&](int k) { return 1 - kM[k]; })});
    e.push_back({"dmat4", "-m", map4(16, [&](int k) { return -kM[k]; })});
    e.push_back({"dmat4", "matrixCompMult(m, m)", map4(16, [&](int k) { return kM[k] * kM[k]; })});
    e.push_back({"dmat4", "transpose(m)", map4(16, [&](int k) { return M(k % 4, k / 4); })});
    e.push_back({"dmat3x2", "transpose(dmat2x3(m))", V{M(0, 0), M(1, 0), M(0, 1), M(1, 1), M(0, 2), M(1, 2)}});
    e.push_back({"dmat4x3", "outerProduct(a.xyz, b)", V{a(0) * b(0), a(1) * b(0), a(2) * b(0), a(0) * b(1), a(1) * b(1), a(2) * b(1), a(0) * b(2), a(1) * b(2), a(2) * b(2), a(0) * b(3), a(1) * b(3), a(2) * b(3)}});
    e.push_back({"double", "determinant(dmat2(m))", V{M(0, 0) * M(1, 1) - M(0, 1) * M(1, 0)}, 4});
    e.push_back({"dmat4", "inverse(m) * m", V{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, -1e-14});
    e.push_back({"dmat3", "inverse(dmat3(m)) * dmat3(m)", V{1, 0, 0, 0, 1, 0, 0, 0, 1}, -1e-14});
    e.push_back({"dvec3", "m[2].wxy", V{M(2, 3), M(2, 0), M(2, 1)}});
    e.push_back({"double", "m[3][2]", V{M(3, 2)}});
    e.push_back({"double", "double(m == m) + 2.0lf * double(m != dmat4(1.0lf))", V{3}});
    // literals
    e.push_back({"dvec4", "dvec4(1.0lf, .5LF, 2e3lf, 1.7976931348623157e308lf)", V{1, 0.5, 2000, 1.7976931348623157e308}});
    e.push_back({"dvec3", "dvec3(0.1lf, 3.141592653589793238462643383279lf, 4.9406564584124654e-324lf * 0.0lf)", V{0.1, M_PI, 0}});
    return e;
}

static bool close_to(double got, double want, double ulp) {
    if (std::isnan(want)) return std::isnan(got);
    if (got == want) return true;
    if (ulp < 0) return fabs(got - want) <= -ulp;
    return std::isfinite(got) && std::isfinite(want) && fabs(got - want) <= ulp * ldexp(1.0, std::ilogb(want == 0 ? 1e-300 : want) - 52);
}

static uint32_t type_rows(const std::string& t, uint32_t& cols) {
    cols = 1;
    if (t == "double") return 1;
    if (t.starts_with("dvec")) return static_cast<uint32_t>(t[4] - '0');
    cols = static_cast<uint32_t>(t[4] - '0');
    return static_cast<uint32_t>(t.size() > 5 ? t[6] - '0' : t[4] - '0');
}

static std::string lf(double x) {
    char b[64];
    snprintf(b, sizeof b, "%.17g", x);
    std::string s = b;
    if (s.find_first_of(".e") == std::string::npos) s += ".0";
    return s + "lf";
}

static void run_fp64_exprs() {
    const std::vector<Expr> es = exprs();
    auto list = [](const double* v, int n) { std::string s; for (int k = 0; k < n; ++k) s += (k ? ", " : "") + lf(v[k]); return s; };
    const std::string consts = "const dvec4 a = dvec4(" + list(kA, 4) + "), b = dvec4(" + list(kB, 4) + "), c = dvec4(" + list(kC, 4) + ");\nconst dmat4 m = dmat4(" +
                               list(kM, 16) + ");\nconst ivec4 i = ivec4(3, -7, 2147483647, 0);\nconst uvec4 u = uvec4(5u, 4000000000u, 0u, 77u);\nconst vec4 f = vec4(0.1, -3.5, 1e20, 7.0);\n";
    for (int mode = 0; mode < 4; ++mode) { // constants, storage buffer, uniforms, one expression in a function with control flow
        std::string head = kFp64;
        head += "layout(local_size_x = 1) in;\n";
        if (mode == 0) head += consts;
        if (mode == 1) head += "layout(std430) buffer In { dvec4 a, b, c; layout(row_major) dmat4 m; ivec4 i; uvec4 u; vec4 f; };\n";
        if (mode == 2) head += "uniform dvec4 a, b, c; uniform dmat4 m; uniform ivec4 i; uniform uvec4 u; uniform vec4 f;\n";
        if (mode == 3) head += "layout(std140) uniform In { dvec4 a, b, c; layout(row_major) dmat4 m; ivec4 i; uvec4 u; vec4 f; };\n";
        for (const Expr& e : es) {
            uint32_t cols, rows = type_rows(e.type, cols);
            std::string s = head + "layout(std430) buffer Out { double r[]; };\n";
            if (mode == 3) s += std::string(e.type) + " get(out " + e.type + " x) { for (int k = 0; k < 3; ++k) if (k == 1) { x = " + e.expr + "; return x; } return " + e.type + "(0.0lf); }\n";
            s += "void main() {\n    " + std::string(mode == 0 ? "const " : "") + e.type + " v = ";
            s += mode == 3 ? e.type + std::string("(0.0lf);\n    ") + e.type + " w = get(v);\n" : e.expr + std::string(";\n");
            for (uint32_t x = 0; x < cols; ++x)
                for (uint32_t y = 0; y < rows; ++y)
                    s += "    r[" + std::to_string(x * rows + y) + "] = " + (cols > 1 ? "v[" + std::to_string(x) + "][" + std::to_string(y) + "]" : rows > 1 ? "v[" + std::to_string(y) + "]" : "v") + ";\n";
            s += "}\n";
            Program p;
            std::string log;
            const bool ok = build_compute(s, p, &log);
            CHECK(ok, "double expression '%s', mode %d: %s", e.expr, mode, log.c_str());
            if (!ok) continue;
            Mem mem{};
    mem.p = &p;
            std::vector<uint32_t> in(96);
            for (int k = 0; k < 4; ++k) put_double(&in[2 * k], kA[k]), put_double(&in[8 + 2 * k], kB[k]), put_double(&in[16 + 2 * k], kC[k]);
            for (int x = 0; x < 4; ++x)
                for (int y = 0; y < 4; ++y) put_double(&in[24 + 2 * (y * 4 + x)], M(x, y));
            memcpy(&in[56], kI, 16), memcpy(&in[60], kU, 16), memcpy(&in[64], kF, 16);
            if (mode == 1 && sbuf_slot(p, "In") >= 0) mem.words[sbuf_slot(p, "In")] = in;
            if (mode == 2)
                for (const Uniform& u : p.uniforms) {
                    const char* n = p.str(u.name);
                    uint32_t* at = &p.defaults[0][u.offset[0]];
                    if (*n == 'm')
                        for (uint32_t x = 0; x < 4; ++x)
                            for (uint32_t y = 0; y < 4; ++y) put_double(at + x * u.col_slots() * 4 + 2 * y, M(x, y));
                    else memcpy(at, &in[*n == 'a' ? 0 : *n == 'b' ? 8 : *n == 'c' ? 16 : *n == 'i' ? 56 : *n == 'u' ? 60 : 64], strchr("abc", *n) ? 32 : 16);
                }
            const int os = sbuf_slot(p, "Out");
            if (os < 0) { CHECK(false, "no output buffer"); continue; }
            mem.words[os].assign(64, 0xcccccccc);
            if (mode == 0) CHECK(!double_ops(p.vs), "'%s' is not folded", e.expr);
            run_module(p, mem, mode == 3 ? std::vector<std::vector<uint32_t>>{in} : std::vector<std::vector<uint32_t>>{});
            for (size_t k = 0; k < e.expect.size(); ++k) {
                const double got = at_double(mem.words[os], k * 8);
                CHECK(close_to(got, e.expect[k], e.ulp), "double expression '%s'[%zu], mode %d: %.17g, not %.17g", e.expr, k, mode, got, e.expect[k]);
            }
            for (size_t k = e.expect.size() * 2; k < 64; ++k)
                if (mem.words[os][k] != 0xcccccccc) { CHECK(false, "'%s' writes too much", e.expr); break; }
        }
    }
}

// Decimal constants round to the nearest double
static void run_fp64_literals() {
    for (uint32_t n = 0; n < 20000; ++n) {
        char s[900];
        if (n & 1) {
            uint32_t w[2] = {d_rnd(~0u), d_rnd(0x7ff00000u)};
            snprintf(s, sizeof s, n & 2 ? "%.17g" : n & 4 ? "%.16e" : "%.25e", get_double(w));
        } else if (n % 64 == 0) { // half way between two doubles, as it is and a digit above
            uint32_t w[2] = {d_rnd(~0u), 0x3ca00000u + d_rnd(0x06000000u)};
            const double x = get_double(w);
            __extension__ typedef long double Wide;
            snprintf(s, sizeof s, "%.*Lf%s", 200, (static_cast<Wide>(x) + static_cast<Wide>(nextafter(x, INFINITY))) / 2, n & 64 ? "1" : "");
        } else {
            size_t k = 0;
            for (uint32_t d = 1 + d_rnd(40); d--;) s[k++] = static_cast<char>('0' + d_rnd(10));
            s[k++] = '.';
            for (uint32_t d = d_rnd(40); d--;) s[k++] = static_cast<char>('0' + d_rnd(10));
            snprintf(s + k, sizeof s - k, "e%d", static_cast<int>(d_rnd(700)) - 370);
        }
        const double got = parse_double(s), want = strtod(s, nullptr);
        CHECK(got == want, "constant %s is %a, not %a", s, got, want);
        if (got != want) return;
    }
}

static void run_fp64_layouts() {
    struct At { const char* name; uint32_t off, array, matrix; };
    const char* decl = "struct S { float f; dvec2 d; double e; };\n"
                       "buffer B { double a; float f; double b; dvec2 c; float g; dvec3 d; double e; float h; dvec4 i; double j[2]; dvec2 k[2]; dvec3 l[2];\n"
                       "    dmat2 m; dmat3 n; layout(row_major) dmat2x3 o; layout(row_major) dmat3x2 q; S s; S t[2]; dmat2x4 w[2]; float z; };\n";
    const At std430[] = {{"a", 0, 0, 0}, {"f", 8, 0, 0}, {"b", 16, 0, 0}, {"c", 32, 0, 0}, {"g", 48, 0, 0}, {"d", 64, 0, 0}, {"e", 88, 0, 0}, {"h", 96, 0, 0},
                         {"i", 128, 0, 0}, {"j", 160, 8, 0}, {"k", 176, 16, 0}, {"l", 224, 32, 0}, {"m", 288, 0, 16}, {"n", 320, 0, 32},
                         {"o", 416, 0, 16}, {"q", 480, 0, 32}, {"s.f", 544, 0, 0}, {"s.d", 560, 0, 0}, {"s.e", 576, 0, 0}, {"t[0].f", 592, 0, 0}, {"t[1].d", 656, 0, 0},
                         {"w", 704, 64, 32}, {"z", 832, 0, 0}};
    const At std140[] = {{"j", 160, 16, 0}, {"k", 192, 16, 0}, {"l", 224, 32, 0}, {"m", 288, 0, 16}, {"n", 320, 0, 32}, {"o", 416, 0, 16}, {"q", 480, 0, 32}, {"s.f", 544, 0, 0},
                         {"s.e", 576, 0, 0}, {"t[1].f", 640, 0, 0}, {"w", 704, 64, 32}, {"z", 832, 0, 0}};
    for (int k = 0; k < 2; ++k) {
        Program p;
        std::string log, s = std::string(kFp64) + "layout(local_size_x = 1) in;\n" + (k ? "layout(std140) " : "layout(std430) ");
        std::string d = decl;
        const size_t cut = d.find("buffer");
        s = std::string(kFp64) + "layout(local_size_x = 1) in;\n" + d.substr(0, cut) + (k ? "layout(std140) " : "layout(std430) ") + d.substr(cut) + "void main() { z = 1.0; }\n";
        const bool ok = build_compute(s, p, &log);
        CHECK(ok, "layout of doubles: %s", log.c_str());
        if (!ok) continue;
        auto check = [&](const At* at, size_t n) {
            for (size_t j = 0; j < n; ++j) {
                const Uniform* u = var_of(p, p.buffer_vars, at[j].name);
                CHECK(u && u->block_offset == at[j].off && u->array_stride == at[j].array && u->matrix_stride == at[j].matrix, "layout %d of '%s': %u, %u, %u, not %u, %u, %u", k, at[j].name,
                      u ? u->block_offset : 0, u ? u->array_stride : 0, u ? u->matrix_stride : 0, at[j].off, at[j].array, at[j].matrix);
            }
        };
        if (k) check(std140, std::size(std140));
        else check(std430, std::size(std430));
    }
}

// Copies of aggregates between memory of different layouts, dynamic indices everywhere
static void run_fp64_memory() {
    const std::string s = std::string(kFp64) + R"(layout(local_size_x = 1) in;
struct S { float f; dvec3 d; dmat2x3 m[2]; double e[3]; };
layout(std430) buffer A { layout(row_major) S sa[3]; int n; };
layout(std140) buffer B { S sb[3]; double out1[12]; dvec4 v4; dvec3 v3; };
layout(std140) uniform U { layout(row_major) S su[2]; };
shared S sh[2];
shared dvec4 vs;
uniform dvec3 uv[4];
uniform dmat3 um[2];
S global;
const dvec3 table[3] = dvec3[](dvec3(1.0lf, 2.0lf, 3.0lf), dvec3(4.0lf), dvec3(5.0lf, 6.0lf, 7.0lf));
double pick(dvec4 v, int k) { return v[k]; }
void main() {
    sb[n - 1] = sa[n];             // row to column major
    sh[n - 2] = sa[n - 1];
    sh[1] = su[n - 1];
    sb[0] = sh[n - 1];
    global = sh[0];
    sb[2] = global;
    sb[n].m[n - 1][n - 2].zx = sa[0].m[1][n - 1].xy;
    sb[2].m[0][1][n] = 42.0lf;
    sa[0].m[n - 1][n - 1][n - 2] = -5.0lf;
    sa[0].m[n - 2][n - 1].zxy = dvec3(7.0lf, 8.0lf, 9.0lf);
    out1[0] = table[n][n - 1];
    out1[1] = uv[n + 1][n];
    out1[2] = um[n - 1][n][n - 1];
    out1[3] = su[n - 1].m[n - 1][n - 1][n];
    out1[4] = su[1].e[n];
    out1[5] = pick(dvec4(1.0lf, 2.0lf, 3.0lf, 4.0lf), n);
    dvec4 t = dvec4(1.0lf, 2.0lf, 3.0lf, 4.0lf);
    t = t.wzyx;
    t.xw = t.wx;
    t[n] += 10.0lf;
    t.yz = t.zy;
    out1[6] = t.x, out1[7] = t.y, out1[8] = t.z, out1[9] = t.w;
    t.zyx += 1.0lf;
    t.w--;
    ++t.x;
    vs = t;
    vs[n - 1] *= 2.0lf;
    v4 = vs.yxwz;
    v4[n] = out1[0];
    v3.yx = v4.zw;
    v3.z = double(n);
    dvec3 arr[3];
    for (int k = 0; k < 3; ++k) arr[k] = dvec3(k, k + 0.5lf, -k);
    out1[10] = arr[n][n - 1], out1[11] = arr[n - 1].z;
}
)";
    Program p;
    std::string log;
    const bool ok = build_compute(s, p, &log);
    CHECK(ok, "memory of doubles: %s", log.c_str());
    if (!ok) return;
    auto find = [&](const gpu::Vec<Uniform>& l, const std::string& n) -> const Uniform& {
        static Uniform none;
        const Uniform* u = var_of(p, l, n.c_str());
        CHECK(u, "no variable '%s'", n.c_str());
        return u ? *u : none;
    };
    auto byte = [](const Uniform& u, uint32_t e, uint32_t c, uint32_t r) { return u.block_offset + e * u.array_stride + (u.row_major ? r * u.matrix_stride + c * 8 : c * u.matrix_stride + r * 8); };
    Mem mem{};
    mem.p = &p;
    auto &A = mem.words[sbuf_slot(p, "A")], &B = mem.words[sbuf_slot(p, "B")];
    A.assign(1000, 0), B.assign(1000, 0);
    std::vector<uint32_t> U(1000);
    // value of every member: 1000 * struct + 100 * member + components
    auto fill_struct = [&](std::vector<uint32_t>& w, const gpu::Vec<Uniform>& l, const std::string& n, double base) {
        const float f = static_cast<float>(base);
        memcpy(&w[find(l, n + ".f").block_offset / 4], &f, 4);
        for (uint32_t r = 0; r < 3; ++r) put_double(&w[find(l, n + ".d").block_offset / 4 + 2 * r], base + 100 + r);
        for (uint32_t x = 0; x < 12; ++x) put_double(&w[byte(find(l, n + ".m"), x / 6, x / 3 % 2, x % 3) / 4], base + 200 + x);
        for (uint32_t r = 0; r < 3; ++r) put_double(&w[byte(find(l, n + ".e"), r, 0, 0) / 4], base + 300 + r);
    };
    auto check_struct = [&](const std::string& n, double base, const std::map<std::string, double>& other) {
        auto is = [&](const std::string& m, double got, double want) {
            const auto it = other.find(m);
            if (it != other.end()) want = it->second;
            CHECK(got == want, "%s.%s is %g, not %g", n.c_str(), m.c_str(), got, want);
        };
        float f;
        memcpy(&f, &B[find(p.buffer_vars, n + ".f").block_offset / 4], 4);
        is("f", f, static_cast<float>(base));
        for (uint32_t r = 0; r < 3; ++r) is("d" + std::to_string(r), at_double(B, find(p.buffer_vars, n + ".d").block_offset + 8 * r), base + 100 + r);
        for (uint32_t x = 0; x < 12; ++x) is("m" + std::to_string(x), at_double(B, byte(find(p.buffer_vars, n + ".m"), x / 6, x / 3 % 2, x % 3)), base + 200 + x);
        for (uint32_t r = 0; r < 3; ++r) is("e" + std::to_string(r), at_double(B, byte(find(p.buffer_vars, n + ".e"), r, 0, 0)), base + 300 + r);
    };
    for (int k = 0; k < 3; ++k) fill_struct(A, p.buffer_vars, "sa[" + std::to_string(k) + "]", 1000 * (k + 1));
    for (int k = 0; k < 2; ++k) fill_struct(U, p.uniforms, "su[" + std::to_string(k) + "]", 1000 * (k + 6));
    A[find(p.buffer_vars, "n").block_offset / 4] = 2;
    const Uniform &uv = find(p.uniforms, "uv"), &um = find(p.uniforms, "um");
    for (uint32_t e = 0; e < 4; ++e)
        for (uint32_t r = 0; r < 3; ++r) put_double(&p.defaults[0][uv.offset[0] + e * uv.col_slots() * 4 + 2 * r], 10 * e + r);
    for (uint32_t e = 0; e < 6; ++e)
        for (uint32_t r = 0; r < 3; ++r) put_double(&p.defaults[0][um.offset[0] + e * um.col_slots() * 4 + 2 * r], 100 + 10 * e + r);
    run_module(p, mem, {U});
    check_struct("sb[0]", 7000, {});
    check_struct("sb[1]", 3000, {});
    check_struct("sb[2]", 2000, {{"m8", 1209}, {"m6", 1210}, {"m5", 42}});
    const double want[] = {6, 32, 100 + 10 * 5 + 1, 7211, 7302, 3, 1, 12, 3, 4, 2.5, -1};
    for (int k = 0; k < 12; ++k) {
        const double got = at_double(B, find(p.buffer_vars, "out1").block_offset + k * 16);
        CHECK(got == want[k], "out1[%d] is %g, not %g", k, got, want[k]);
    }
    // t = (1, 12, 3, 4) -> (3, 13, 4, 3), vs.y doubled
    const double v4[] = {26, 3, 6, 4}, v3[] = {4, 6, 2};
    for (int k = 0; k < 4; ++k) CHECK(at_double(B, find(p.buffer_vars, "v4").block_offset + 8 * k) == v4[k], "v4[%d] is %g", k, at_double(B, find(p.buffer_vars, "v4").block_offset + 8 * k));
    for (int k = 0; k < 3; ++k) CHECK(at_double(B, find(p.buffer_vars, "v3").block_offset + 8 * k) == v3[k], "v3[%d] is %g", k, at_double(B, find(p.buffer_vars, "v3").block_offset + 8 * k));
    const Uniform& am = find(p.buffer_vars, "sa[0].m");
    const double ma[4] = {at_double(A, byte(am, 1, 1, 0)), at_double(A, byte(am, 0, 1, 2)), at_double(A, byte(am, 0, 1, 0)), at_double(A, byte(am, 0, 1, 1))}, mw[4] = {-5, 7, 8, 9};
    for (int k = 0; k < 4; ++k) CHECK(ma[k] == mw[k], "sa[0].m part %d is %g, not %g", k, ma[k], mw[k]);
}

static bool build_draw(const std::string& v, const std::string& f, Program& p, std::string& log, const std::vector<const char*>& capture = {}, bool on = true) {
    const Options o = fp64_options(on);
    Shader vs, fs;
    if (!compile(Stage::kVertex, v.data(), v.size(), o, vs)) return log = "vertex: " + std::string(L(vs.log)), false;
    if (!compile(Stage::kFragment, f.data(), f.size(), o, fs)) return log = "fragment: " + std::string(L(fs.log)), false;
    Capture c;
    c.names = capture.data(), c.count = static_cast<uint32_t>(capture.size()), c.max_comps = 64;
    const bool ok = link(vs, fs, nullptr, 0, p, nullptr, 0, c);
    return log = L(p.log), ok;
}

static void run_fp64_link() {
    const std::string h = "#version 400\n", v41 = "#version 410\n", v45 = "#version 450\n", pos = "void main() { gl_Position = vec4(0.0); }\n", red = "out vec4 c; void main() { c = vec4(1.0); }\n";
    struct Case {
        const char* name;
        std::string vs, fs;
        const char* error; // part of the message, null when it has to link
        std::vector<const char*> capture = {};
    };
    auto body = [&](const char* b) { return h + "uniform double d; uniform dvec2 d2; uniform int i; void main() { " + b + " gl_Position = vec4(0.0); }\n"; };
    const std::string F = h + red;
    const std::vector<Case> cases = {
        {"fragment input without flat", h + "out dvec2 x; void main() { x = dvec2(1.0lf); gl_Position = vec4(0.0); }\n", h + "in dvec2 x; out vec4 c; void main() { c = vec4(x.x); }\n", "flat"},
        {"in a structure", F, h + "struct S { double a; }; in S x; out vec4 c; void main() { c = vec4(x.a); }\n", "flat"},
        {"flat", h + "flat out dvec2 x; void main() { x = dvec2(1.0lf); gl_Position = vec4(0.0); }\n", h + "flat in dvec2 x; out vec4 c; void main() { c = vec4(x.x); }\n", nullptr},
        {"without the extension", "#version 330\nuniform double d; " + pos, "#version 330\n" + red, ""},
        {"literal without the extension", "#version 330\nvoid main() { gl_Position = vec4(1.0lf); }\n", "#version 330\n" + red, ""},
        {"old name", "#version 330\nvoid main() { float dvec5 = 1.0, e = 2.0; gl_Position = vec4(dvec5 + e); }\n", "#version 330\n" + red, nullptr},
        {"double to float", body("float f = d;"), F, ""},
        {"double to int", body("int k = 1.0lf;"), F, ""},
        {"double to float argument", body("float f = sin(d);"), F, ""},
        {"modulus", body("double f = d % 2;"), F, ""},
        {"shift", body("dvec2 f = d2 << 1;"), F, ""},
        {"complement", body("dvec2 f = ~d2;"), F, ""},
        {"condition", body("if (d) gl_PointSize = 1.0;"), F, ""},
        {"selector", body("switch (d) { case 1: break; }"), F, ""},
        {"index", body("double f = d2[d];"), F, ""},
        {"vector sizes", body("dvec3 f = d2 + dvec3(1.0lf);"), F, ""},
        {"vector from a matrix", body("dvec3 f = dmat3(1.0lf);"), F, ""},
        {"float matrix", body("dmat2 f = mat2(1.0); dmat2x3 g = mat2x3(1.0) + dmat2x3(2.0lf); dvec2 k = i * d2; k *= 2; k += vec2(1.0); gl_PointSize = float(f[1][1] + g[1][2] + k.y);"), F, nullptr},
        {"no conversion back", body("mat2 f = dmat2(1.0lf);"), F, ""},
        {"fragment output", F, h + "out dvec4 c; void main() { c = dvec4(1.0lf); }\n", ""},
        {"derivative", h + pos, h + "uniform double d; out vec4 c; void main() { c = vec4(dFdx(d)); }\n", ""},
        {"attribute in 4.00", h + "in dvec2 a; void main() { gl_Position = vec4(a, a); }\n", F, ""},
        {"attribute in 4.10", v41 + "in dvec2 a; void main() { gl_Position = vec4(a, a); }\n", F, nullptr},
        {"component 1", v45 + "layout(location = 0, component = 1) flat out double x; " + pos, F, ""},
        {"component 2 of a dvec2", v45 + "layout(location = 0, component = 2) flat out dvec2 x; " + pos, F, ""},
        {"component of a dvec3", v45 + "layout(location = 0, component = 2) flat out dvec3 x; " + pos, F, ""},
        {"two doubles at a location", v45 + "layout(location = 0) flat out double x; layout(location = 0, component = 2) flat out double y; void main() { x = y = 1.0lf; gl_Position = vec4(0.0); }\n",
         v45 + "layout(location = 0) flat in double x; layout(location = 0, component = 2) flat in double y; out vec4 c; void main() { c = vec4(x, y, x, y); }\n", nullptr},
        {"dvec3 covers two locations", v45 + "layout(location = 0) flat out dvec3 x; layout(location = 1) flat out float y; void main() { x = dvec3(1.0lf); y = 1.0; gl_Position = vec4(0.0); }\n", F, "location"},
        {"dvec4 and the location behind", v45 + "layout(location = 0) flat out dvec4 x; layout(location = 2) out float y; void main() { x = dvec4(1.0lf); y = 1.0; gl_Position = vec4(0.0); }\n",
         v45 + "layout(location = 0) flat in dvec4 x; layout(location = 2) in float y; out vec4 c; void main() { c = vec4(x) + y; }\n", nullptr},
        {"offset 4", v45 + "layout(xfb_buffer = 0, xfb_offset = 4) flat out double x; " + pos, F, ""},
        {"stride 12", v45 + "layout(xfb_buffer = 0, xfb_stride = 12) out; layout(xfb_offset = 0) flat out double x; void main() { x = 1.0lf; gl_Position = vec4(0.0); }\n", F, "8"},
        {"undeclared capture", h + "flat out dvec3 x; out float y; void main() { x = dvec3(1.0lf); y = 2.0; gl_Position = vec4(0.0); }\n", F, nullptr, {"y", "x"}},
        {"too many attributes", v41 + "in dmat4 a, b; in vec4 e; void main() { gl_Position = vec4((a + b)[0]) + e; }\n", F, "too many"},
        {"all attributes", v41 + "in dmat4 a; in dmat2x3 b; in dmat2 d; in vec2 e; in dvec2 f; void main() { gl_Position = vec4(a[0]) + vec4(b[1], 1.0lf) + vec4(d[0], e) + vec4(f, f); }\n", F, nullptr},
        {"subroutine overloads", h + "double f(double x) { return 1.0lf; } float f(float x) { return 2.0; } void main() { gl_Position = vec4(f(1), f(1.0lf), f(1u), 0.0); }\n", F, nullptr},
        {"ambiguous", h + "float f(float x, double y) { return 1.0; } float f(double x, float y) { return 2.0; } void main() { gl_Position = vec4(f(1, 1)); }\n", F, ""},
        {"dvec of integers", h + "float f(dvec2 x) { return 1.0; } float f(vec2 x, int y) { return 2.0; } void main() { gl_Position = vec4(f(ivec2(1))); }\n", F, nullptr},
    };
    for (const Case& c : cases) {
        Program p;
        std::string log;
        const bool ok = build_draw(c.vs, c.fs, p, log, c.capture);
        CHECK(ok == !c.error, "%s: %s", c.name, ok ? "accepted" : log.c_str());
        if (!ok && c.error) CHECK(log.find(c.error) != std::string::npos && log.find("internal") == std::string::npos, "%s: %s", c.name, log.c_str());
        if (getenv("FP64_LOG") && !ok) printf("%s: %s", c.name, log.c_str());
    }
    { // every half at an input of its own
        Program p;
        std::string log;
        CHECK(build_draw(cases[cases.size() - 4].vs, F, p, log), "%s", log.c_str());
        uint32_t used = 0, n = 0;
        for (const Attribute& a : p.attribs)
            for (uint32_t k = 0; k < a.locs; ++k, ++n) {
                CHECK(!(used >> (a.location + k) & 1), "location %u twice", a.location + k);
                used |= 1u << (a.location + k);
            }
        CHECK(n == 10, "%u locations", n);
        for (const AttribHalf& h2 : p.attrib_halves) {
            CHECK(h2.input < 16 && !(used >> h2.input & 1) && used >> h2.location & 1, "half of %u in %u", h2.location, h2.input);
            used |= 1u << h2.input, ++n;
        }
        CHECK(n == 16 && p.attrib_halves.size() == 6, "%u inputs", n);
        gpu::Vec<uint8_t> blob;
        Program q;
        CHECK(save(p, 7, blob) && load(blob.data(), blob.size(), 7, fp64_options(true), q) && q.attrib_halves.size() == 6 && q.attrib_halves[5].input == p.attrib_halves[5].input, "halves are lost in a binary");
        for (const Resource& r : p.inputs)
            if (!strcmp(p.str(r.name), "b")) CHECK(r.type == GlType::kDMat2x3, "type of b");
    }
    { // a tight record, and one the shader lays out
        Program p;
        std::string log;
        CHECK(build_draw(h + "flat out dvec3 x; out float y; void main() { x = dvec3(1.0lf); y = 2.0; gl_Position = vec4(0.0); }\n", F, p, log, {"y", "x"}), "%s", log.c_str());
        CHECK(p.capture_stride[0] == 28 && p.captured.size() == 2 && p.captured[1].offset == 4 && p.captured[1].type == GlType::kDVec3, "captured %u bytes", p.capture_stride[0]);
        Program q;
        CHECK(build_draw(v45 + "struct S { float a; dvec3 b; float c; }; layout(xfb_buffer = 1, xfb_offset = 8) flat out S s[2]; layout(xfb_buffer = 1, xfb_offset = 88) flat out float z;\n"
                                "void main() { s[0] = s[1] = S(1.0, dvec3(2.0lf), 3.0); z = 1.0; gl_Position = vec4(0.0); }\n", F, q, log), "%s", log.c_str());
        const uint32_t want[] = {8, 16, 40, 48, 56, 80, 88};
        CHECK(q.captured.size() == 7 && q.capture_stride[1] == 96, "%zu captured, stride %u", size_t(q.captured.size()), q.capture_stride[1]);
        for (uint32_t k = 0; k < 7 && k < q.captured.size(); ++k) CHECK(q.captured[k].offset == want[k], "%s at %u, not %u", q.str(q.captured[k].name), q.captured[k].offset, want[k]);
    }
}
