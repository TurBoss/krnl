// Host test: JIT barrier yield and resume with loops, breaks and if/else around barriers, 4 and 16 lane runs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/mem.h"
#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "core/util/sw_pipe.h"
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using namespace gpu;
using namespace gpu::shader;
namespace ip = gpu::shader::interp;
namespace G = gpu::shader::glsl;

static int fails, checks;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                                         \
            ++fails;                                                                                                   \
        }                                                                                                              \
    } while (0)

// ---- Machine level: hand-built IR, every lane group of a run must reach each barrier before any passes it

struct Store {
    uint32_t round, group, lane, addr, value;
};
struct Rec {
    ip::Machine* m;
    uint32_t round = 0;
    std::vector<Store> st;
};

static void rec_mem(void* user, const ip::MemReq& q) {
    Rec& r = *static_cast<Rec*>(user);
    if (q.op != Op::kStG) return;
    for (uint32_t l = 0; l < ip::kLanes; ++l)
        if (q.lanes >> l & 1) r.st.push_back({r.round, r.m->group(), l, q.src[0]->v[0][l], q.src[1]->v[0][l]});
}

// Stores lid (address) and value; value is a temp or an immediate
static void store(Module& m, uint32_t lid_in, const Src& v) { m.emit(Op::kStG, {}, isrc(lid_in, 0), v).unit = 0; }

struct Built {
    Module m;
    uint32_t lid = 0, i = 0, j = 0, t = 0, one = 0, base = 0;
};

static void begin(Built& b) {
    b.m.stage = Stage::kCompute;
    b.m.local_size[0] = 16;
    b.m.sbuf(0, true);
    b.m.cbuf(0, 1);
    b.lid = b.m.input(Sem::kLocalIndex);
    b.i = b.m.temp(), b.j = b.m.temp(), b.t = b.m.temp();
    b.one = b.m.imm_u(1, 1000, 2000, 9999);
    b.base = b.m.imm_u(0, 0, 0, 0);
}

// for (i = 0; ; ++i) { if (i >= c.x) break; st(i); barrier(); if (c.y) { st(1000 + i); barrier(); } else { st(2000 + i);
// barrier(); } } st(9999)
static void build_loop_if(Built& b) {
    begin(b);
    Module& m = b.m;
    m.emit(Op::kMov, rdst(b.i, 1), msrc(b.base, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, rdst(b.t, 1), rsrc(b.i, 0), csrc(0, 0, 0));
    m.emit(Op::kIf, {}, rsrc(b.t, 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    store(m, b.lid, rsrc(b.i, 0));
    m.emit(Op::kBarrier);
    m.emit(Op::kIf, {}, csrc(0, 0, 0x55));
    m.emit(Op::kIAdd, rdst(b.t, 1), rsrc(b.i, 0), msrc(b.one, 0x55));
    store(m, b.lid, rsrc(b.t, 0));
    m.emit(Op::kBarrier);
    m.emit(Op::kElse);
    m.emit(Op::kIAdd, rdst(b.t, 1), rsrc(b.i, 0), msrc(b.one, 0xaa));
    store(m, b.lid, rsrc(b.t, 0));
    m.emit(Op::kBarrier);
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, rdst(b.i, 1), rsrc(b.i, 0), msrc(b.one, 0));
    m.emit(Op::kEndLoop);
    store(m, b.lid, msrc(b.one, 0xff));
}

// for (i = 0; ; ++i) { if (i >= c.x) break; for (j = 0; ; ++j) { if (j >= c.z) break; st(i * 16 + j); barrier(); }
// barrier(); if (i == c.w) continue; st(1000 + i); } st(9999)
static void build_nested(Built& b) {
    begin(b);
    Module& m = b.m;
    const uint32_t k16 = m.imm_u(16, 0, 0, 0);
    m.emit(Op::kMov, rdst(b.i, 1), msrc(b.base, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, rdst(b.t, 1), rsrc(b.i, 0), csrc(0, 0, 0));
    m.emit(Op::kIf, {}, rsrc(b.t, 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, rdst(b.j, 1), msrc(b.base, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, rdst(b.t, 1), rsrc(b.j, 0), csrc(0, 0, 0xaa));
    m.emit(Op::kIf, {}, rsrc(b.t, 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kIMul, rdst(b.t, 1), rsrc(b.i, 0), msrc(k16, 0));
    m.emit(Op::kIAdd, rdst(b.t, 1), rsrc(b.t, 0), rsrc(b.j, 0));
    store(m, b.lid, rsrc(b.t, 0));
    m.emit(Op::kBarrier);
    m.emit(Op::kIAdd, rdst(b.j, 1), rsrc(b.j, 0), msrc(b.one, 0));
    m.emit(Op::kEndLoop);
    m.emit(Op::kBarrier);
    m.emit(Op::kIAdd, rdst(b.i, 1), rsrc(b.i, 0), msrc(b.one, 0));
    m.emit(Op::kIEq, rdst(b.t, 1), rsrc(b.i, 0), csrc(0, 0, 0xff));
    m.emit(Op::kIf, {}, rsrc(b.t, 0));
    m.emit(Op::kCont);
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, rdst(b.t, 1), rsrc(b.i, 0), msrc(b.one, 0x55));
    store(m, b.lid, rsrc(b.t, 0));
    m.emit(Op::kEndLoop);
    store(m, b.lid, msrc(b.one, 0xff));
}

// st(1); barrier(); st(1000); barrier(); st(9999): no control flow, only the groups of the run in step
static void build_straight(Built& b) {
    begin(b);
    Module& m = b.m;
    store(m, b.lid, msrc(b.one, 0));
    m.emit(Op::kBarrier);
    store(m, b.lid, msrc(b.one, 0x55));
    m.emit(Op::kBarrier);
    store(m, b.lid, msrc(b.one, 0xff));
}

// Lane-dependent trip count (barrier in non-uniform control flow, undefined in GLSL): has to end, values unchecked
static void build_divergent(Built& b) {
    begin(b);
    Module& m = b.m;
    m.emit(Op::kMov, rdst(b.i, 1), msrc(b.base, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, rdst(b.t, 1), rsrc(b.i, 0), isrc(b.lid, 0));
    m.emit(Op::kIf, {}, rsrc(b.t, 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    store(m, b.lid, rsrc(b.i, 0));
    m.emit(Op::kBarrier);
    m.emit(Op::kIAdd, rdst(b.i, 1), rsrc(b.i, 0), msrc(b.one, 0));
    m.emit(Op::kEndLoop);
    store(m, b.lid, msrc(b.one, 0xff));
}

// Runs `lanes` of one 16-lane machine (or 4-lane machines, one per group, as sw_compute) until done
static bool run_machine(const Module& mod, uint32_t lanes, const uint32_t c[4], bool split, std::vector<std::vector<Store>>& out,
                        uint32_t& rounds) {
    const char* err = nullptr;
    if (!validate(mod, &err)) {
        printf("validate: %s\n", err);
        return false;
    }
    ip::Program* p = ip::create(mod);
    if (!p) return false;
    const uint32_t nm = split ? ip::kGroups : 1;
    std::vector<ip::Machine> ms(nm);
    std::vector<Rec> rec(nm);
    std::vector<bool> done(nm);
    for (uint32_t k = 0; k < nm; ++k) {
        ip::Machine& m = ms[k];
        rec[k].m = &m;
        m.bind(p);
        m.set_mem(rec_mem, &rec[k]);
        m.set_cbuf(0, reinterpret_cast<const uint8_t*>(c), 16);
        for (uint32_t g = 0; g < ip::kGroups; ++g)
            for (uint32_t l = 0; l < ip::kLanes; ++l) m.in(0, 0, g)->v[0][l] = (split ? k * 4 : g * 4) + l;
        const uint32_t ml = split ? (lanes >> (4 * k) & 0xf) : lanes;
        m.start(ml, false, true);
        done[k] = !ml;
    }
    rounds = 0;
    for (bool left = true; left && rounds < 10000; ++rounds) {
        left = false;
        for (uint32_t k = 0; k < nm; ++k) {
            if (done[k]) continue;
            rec[k].round = rounds;
            done[k] = ms[k].resume();
            left |= !done[k];
        }
    }
    out.assign(1, {});
    for (uint32_t k = 0; k < nm; ++k)
        for (Store s : rec[k].st) {
            if (split) s.group = k;
            out[0].push_back(s);
        }
    ip::destroy(p);
    return rounds < 10000;
}

// Expected stores per round of each lane, simulated on the host
using Rounds = std::vector<std::vector<uint32_t>>;

static void expect_loop_if(Rounds& e, uint32_t n, uint32_t y) {
    for (uint32_t i = 0; i < n; ++i) e.push_back({i}), e.push_back({(y ? 1000 : 2000) + i});
    e.push_back({9999});
}
static void expect_nested(Rounds& e, uint32_t n, uint32_t inner, uint32_t skip) {
    std::vector<uint32_t> cur;
    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t j = 0; j < inner; ++j) {
            cur.push_back(i * 16 + j);
            e.push_back(cur), cur.clear();
        }
        e.push_back(cur), cur.clear(); // barrier after the inner loop
        if (i + 1 != skip) cur.push_back(1000 + i + 1);
    }
    cur.push_back(9999);
    e.push_back(cur);
}

static void check_rounds(const char* name, const std::vector<Store>& st, uint32_t lanes, const Rounds& e, uint32_t rounds) {
    bool good = rounds == e.size();
    if (!good) printf("  %s: %u rounds, expected %zu\n", name, rounds, e.size());
    for (uint32_t r = 0; r < e.size() && good; ++r)
        for (uint32_t lane = 0; lane < 16 && good; ++lane) {
            std::vector<uint32_t> got;
            for (const Store& s : st)
                if (s.round == r && s.addr == lane) {
                    got.push_back(s.value);
                    if (s.group * 4 + s.lane != lane) good = false;
                }
            const std::vector<uint32_t> want = lanes >> lane & 1 ? e[r] : std::vector<uint32_t>{};
            if (got != want) {
                printf("  %s: round %u lane %u: got", name, r, lane);
                for (uint32_t v : got) printf(" %u", v);
                printf(", expected");
                for (uint32_t v : want) printf(" %u", v);
                printf("\n");
                good = false;
            }
        }
    CHECK(good);
}

static void machine_case(const char* name, void (*build)(Built&), uint32_t lanes, const uint32_t c[4], bool split, const Rounds& e) {
    Built b;
    build(b);
    std::vector<std::vector<Store>> st;
    uint32_t rounds = 0;
    const bool ended = run_machine(b.m, lanes, c, split, st, rounds);
    if (!ended) printf("  %s: no end after %u rounds\n", name, rounds);
    CHECK(ended);
    if (ended) check_rounds(name, st[0], lanes, e, rounds);
}

// ---- sw_compute: GLSL compute shaders through the software pipe

struct Cs {
    G::Shader* sh = gpu::make<G::Shader>();
    G::Program* prg = gpu::make<G::Program>();
    bool ok = false;
    explicit Cs(const std::string& src) {
        G::Options co;
        co.max_version = 430, co.compute = co.storage_buffers = true;
        co.max_storage_blocks[2] = co.max_combined_storage_blocks = co.max_storage_bindings = 16;
        co.max_storage_block_size = 1u << 27;
        co.max_group_count[0] = co.max_group_count[1] = co.max_group_count[2] = 65535;
        co.max_group_size[0] = co.max_group_size[1] = 1024, co.max_group_size[2] = 64;
        co.max_group_invocations = 1024, co.max_shared_bytes = 49152, co.max_compute_texture_units = 16;
        ok = G::compile(Stage::kCompute, src.data(), src.size(), co, *sh);
        if (!ok) printf("compile: %s\n", sh->log.data() ? sh->log.data() : "?");
        ok = ok && G::link_compute(*sh, *prg) && prg->compute && !prg->storage.empty();
    }
    // Buffers by binding
    bool run(const std::vector<std::pair<uint32_t, void*>>& bufs, const std::vector<size_t>& bytes, uint32_t groups) {
        if (!ok) return false;
        pipe::State st{};
        st.cs_ir = &prg->vs;
        for (size_t k = 0; k < bufs.size(); ++k)
            for (const G::StorageBlock& b : prg->storage)
                if (b.binding == bufs[k].first) st.sbuf[b.slot[0]] = {reinterpret_cast<uint64_t>(bufs[k].second), bytes[k]};
        pipe::Dispatch d;
        d.groups[0] = groups, d.groups[1] = d.groups[2] = 1;
        return sw::sw_pipe_dispatch(nullptr, ~0ull, st, d);
    }
    ~Cs() { gpu::destroy(sh), gpu::destroy(prg); }
    bool run(std::vector<uint32_t>& buf, uint32_t groups) {
        if (!ok) return false;
        pipe::State st{};
        st.cs_ir = &prg->vs;
        st.sbuf[prg->storage[0].slot[0]] = {reinterpret_cast<uint64_t>(buf.data()), buf.size() * 4};
        pipe::Dispatch d;
        d.groups[0] = groups, d.groups[1] = d.groups[2] = 1;
        return sw::sw_pipe_dispatch(nullptr, ~0ull, st, d);
    }
};

static const char* kHead = "#version 430\nlayout(local_size_x = 64) in;\n"
                           "layout(std430, binding = 0) buffer B { uint n; uint y; uint m; uint skip; uint o[256]; };\n"
                           "shared uint s[64];\n";

// Uniform break before a barrier inside a loop
static void cs_break(uint32_t n) {
    Cs k(std::string(kHead) + "void main() { uint i = gl_LocalInvocationID.x; s[i] = i; barrier(); uint acc = 0u;\n"
                              "  for (uint t = 0u; t < 100u; ++t) { if (t >= n) break; acc += s[(i + t) % 64u]; barrier();\n"
                              "    s[i] = s[i] + 1u; barrier(); }\n"
                              "  o[gl_GlobalInvocationID.x] = acc; }\n");
    CHECK(k.ok);
    std::vector<uint32_t> buf(4 + 256, 0);
    buf[0] = n;
    CHECK(k.run(buf, 2));
    bool good = true;
    for (uint32_t x = 0; x < 128; ++x) {
        const uint32_t i = x % 64;
        uint32_t acc = 0;
        for (uint32_t t = 0; t < n && t < 100; ++t) acc += (i + t) % 64 + t;
        good &= buf[4 + x] == acc;
    }
    if (!good) printf("  cs_break n=%u: o[0] %u o[1] %u\n", n, buf[4], buf[5]);
    CHECK(good);
}

// Barriers in both branches of if/else with a uniform condition, inside a loop with a uniform continue
static void cs_if_else(uint32_t y, uint32_t skip) {
    Cs k(std::string(kHead) + "void main() { uint i = gl_LocalInvocationID.x; s[i] = 0u; barrier(); uint acc = 0u;\n"
                              "  for (uint t = 0u; t < n; ++t) {\n"
                              "    if (t == skip) continue;\n"
                              "    if (y != 0u) { s[i] = t + i; barrier(); acc += s[63u - i]; }\n"
                              "    else { s[i] = 2u * t; barrier(); acc += s[(i + 1u) % 64u] + 1u; }\n"
                              "    barrier(); }\n"
                              "  o[gl_GlobalInvocationID.x] = acc; }\n");
    CHECK(k.ok);
    std::vector<uint32_t> buf(4 + 256, 0);
    buf[0] = 5, buf[1] = y, buf[3] = skip;
    CHECK(k.run(buf, 1));
    bool good = true;
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t acc = 0;
        for (uint32_t t = 0; t < 5; ++t)
            if (t != skip) acc += y ? t + (63 - i) : 2 * t + 1;
        good &= buf[4 + i] == acc;
    }
    if (!good) printf("  cs_if_else y=%u skip=%u: o[0] %u\n", y, skip, buf[4]);
    CHECK(good);
}

// Nested loops, uniform breaks in both, barriers in the inner and the outer loop
static void cs_nested(uint32_t n, uint32_t m) {
    Cs k(std::string(kHead) + "void main() { uint i = gl_LocalInvocationID.x; s[i] = i; barrier(); uint acc = 0u;\n"
                              "  for (uint a = 0u; ; ++a) { if (a >= n) break;\n"
                              "    for (uint b = 0u; ; ++b) { if (b >= m) break; acc += s[(i + a + b) % 64u]; barrier(); }\n"
                              "    s[i] = s[i] + 1u; barrier(); }\n"
                              "  o[gl_GlobalInvocationID.x] = acc; }\n");
    CHECK(k.ok);
    std::vector<uint32_t> buf(4 + 256, 0);
    buf[0] = n, buf[2] = m;
    CHECK(k.run(buf, 1));
    bool good = true;
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t acc = 0;
        for (uint32_t a = 0; a < n; ++a)
            for (uint32_t b = 0; b < m; ++b) acc += (i + a + b) % 64 + a;
        good &= buf[4 + i] == acc;
    }
    if (!good) printf("  cs_nested n=%u m=%u: o[0] %u\n", n, m, buf[4]);
    CHECK(good);
}

// Tree reduction: the loop ends by its condition, a barrier at the end of every iteration
static void cs_reduce() {
    Cs k(std::string(kHead) + "void main() { uint i = gl_LocalInvocationID.x; s[i] = i + 1u; barrier();\n"
                              "  for (uint h = 32u; h > 0u; h >>= 1) { if (i < h) s[i] += s[i + h]; barrier(); }\n"
                              "  o[gl_GlobalInvocationID.x] = s[0]; }\n");
    CHECK(k.ok);
    std::vector<uint32_t> buf(4 + 256, 0);
    CHECK(k.run(buf, 2));
    bool good = true;
    for (uint32_t x = 0; x < 128; ++x) good &= buf[4 + x] == 64 * 65 / 2;
    CHECK(good);
}

// Shapes of the qcom-adreno ir3 codegen test: tree reduction with barriers in a loop over the workgroup size
static std::string local(const uint32_t l[3]) {
    char b[96];
    snprintf(b, sizeof(b), "#version 430\nlayout(local_size_x = %u, local_size_y = %u, local_size_z = %u) in;\n", l[0], l[1], l[2]);
    return b;
}
static const char* kGid = "uint gid() { return gl_WorkGroupID.x * gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z +\n"
                          "  gl_LocalInvocationIndex; }\n";

static void cs_shared_reduce(const uint32_t l[3]) {
    Cs k(local(l) + kGid +
         "layout(std430, binding = 0) readonly buffer I { uint v[]; } a;\n"
         "layout(std430, binding = 1) writeonly buffer O { uint v[]; } o;\n"
         "shared uint s[1024];\n"
         "void main() { uint l = gl_LocalInvocationIndex, n = gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z;\n"
         "  s[l] = a.v[gid()]; barrier();\n"
         "  for (uint w = 1u; w < n; w *= 2u) { uint t = 0u; if ((l % (2u * w)) == 0u && l + w < n) t = s[l + w];\n"
         "    barrier(); if ((l % (2u * w)) == 0u) s[l] += t; barrier(); }\n"
         "  o.v[gid()] = s[0] + s[n - 1u - l] * 3u; }\n");
    CHECK(k.ok);
    const uint32_t n = l[0] * l[1] * l[2];
    std::vector<uint32_t> in(2 * n), out(2 * n, 0xdeadbeef);
    uint32_t x = 12345;
    for (uint32_t& v : in) x = x * 1103515245u + 12345u, v = x;
    CHECK(k.run({{0, in.data()}, {1, out.data()}}, {in.size() * 4, out.size() * 4}, 2));
    bool good = true;
    for (uint32_t g = 0; g < 2; ++g) {
        std::vector<uint32_t> s(n, 0);
        for (uint32_t j = 0; j < n; ++j) {
            const uint32_t span = j ? 1u << __builtin_ctz(j) : n;
            for (uint32_t i = j; i < j + span && i < n; ++i) s[j] += in[g * n + i];
        }
        for (uint32_t li = 0; li < n; ++li) good &= out[g * n + li] == s[0] + s[n - 1 - li] * 3u;
    }
    if (!good) printf("  shared-reduce %ux%ux%u: o[0] %08x\n", l[0], l[1], l[2], out[0]);
    CHECK(good);
}

static void cs_shared_float(const uint32_t l[3]) {
    Cs k(local(l) + kGid +
         "layout(std430, binding = 0) readonly buffer I { vec4 v[]; } a;\n"
         "layout(std430, binding = 1) writeonly buffer O { vec4 v[]; } o;\n"
         "shared vec4 s[256];\n"
         "void main() { uint l = gl_LocalInvocationIndex, n = gl_WorkGroupSize.x * gl_WorkGroupSize.y;\n"
         "  s[l] = a.v[gid()] * 2.0; memoryBarrierShared(); barrier();\n"
         "  vec4 t = s[(l * 7u + 3u) % n] + s[n - 1u - l].wzyx; barrier(); s[l] = t; barrier();\n"
         "  o.v[gid()] = s[(l + 1u) % n] - t; }\n");
    CHECK(k.ok);
    const uint32_t n = l[0] * l[1];
    std::vector<float> in(2 * n * 4), out(2 * n * 4, -1.0f);
    for (uint32_t i = 0; i < in.size(); ++i) in[i] = float(i % 97) * 0.25f - 7.0f;
    CHECK(k.run({{0, in.data()}, {1, out.data()}}, {in.size() * 4, out.size() * 4}, 2));
    bool good = true;
    for (uint32_t g = 0; g < 2; ++g) {
        std::vector<float> s(n * 4), t(n * 4);
        for (uint32_t i = 0; i < n * 4; ++i) s[i] = in[g * n * 4 + i] * 2.0f;
        for (uint32_t i = 0; i < n; ++i)
            for (uint32_t c = 0; c < 4; ++c) t[i * 4 + c] = s[(i * 7 + 3) % n * 4 + c] + s[(n - 1 - i) * 4 + 3 - c];
        for (uint32_t i = 0; i < n; ++i)
            for (uint32_t c = 0; c < 4; ++c) good &= out[(g * n + i) * 4 + c] == t[(i + 1) % n * 4 + c] - t[i * 4 + c];
    }
    if (!good) printf("  shared-float %ux%u: o[0] %g\n", l[0], l[1], out[0]);
    CHECK(good);
}

// ---- watchdog: every case in a child process with a time limit

static int cases, case_fails;

static void run_case(const char* name, const std::function<void()>& fn) {
    if (const char* only = getenv("JBT_ONLY"); only && !strstr(name, only)) return; // name filter
    ++cases;
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        alarm(20);
        fn();
        if (fails) printf("  %d of %d checks failed\n", fails, checks);
        fflush(stdout);
        _exit(fails ? 1 : 0);
    }
    int ws = 0;
    waitpid(pid, &ws, 0);
    if (WIFEXITED(ws) && WEXITSTATUS(ws) == 0) return;
    ++case_fails;
    if (WIFSIGNALED(ws) && WTERMSIG(ws) == SIGALRM) printf("HANG %s (killed after 20 s)\n", name);
    else if (WIFSIGNALED(ws)) printf("CRASH %s (signal %d)\n", name, WTERMSIG(ws));
    else printf("FAIL %s\n", name);
}

int main() {
    for (uint32_t split = 0; split < 2; ++split)
        for (uint32_t lanes : {0xffffu, 0x3fffu, 0x00ffu, 0xfu}) {
            if (split && lanes == 0xf) continue;
            char nm[96];
            const char* how = split ? "4-lane machines" : "16-lane machine";
            for (uint32_t n : {0u, 1u, 3u})
                for (uint32_t y : {0u, 1u}) {
                    snprintf(nm, sizeof(nm), "loop_if %s lanes %04x n %u y %u", how, lanes, n, y);
                    run_case(nm, [=] {
                        const uint32_t c[4] = {n, y, 0, 0};
                        Rounds e;
                        expect_loop_if(e, n, y);
                        machine_case(nm, build_loop_if, lanes, c, split, e);
                    });
                }
            for (uint32_t n : {0u, 2u, 3u})
                for (uint32_t inner : {0u, 2u}) {
                    snprintf(nm, sizeof(nm), "nested %s lanes %04x n %u inner %u", how, lanes, n, inner);
                    run_case(nm, [=] {
                        const uint32_t c[4] = {n, 0, inner, 2};
                        Rounds e;
                        expect_nested(e, n, inner, 2);
                        machine_case(nm, build_nested, lanes, c, split, e);
                    });
                }
            snprintf(nm, sizeof(nm), "straight %s lanes %04x", how, lanes);
            run_case(nm, [=] {
                const uint32_t c[4] = {};
                machine_case(nm, build_straight, lanes, c, split, Rounds{{1}, {1000}, {9999}});
            });
            snprintf(nm, sizeof(nm), "divergent %s lanes %04x", how, lanes);
            run_case(nm, [=] {
                Built b;
                build_divergent(b);
                std::vector<std::vector<Store>> st;
                uint32_t rounds = 0;
                const uint32_t c[4] = {};
                const bool ended = run_machine(b.m, lanes, c, split, st, rounds);
                if (!ended) printf("  %s: no end\n", nm);
                CHECK(ended);
                uint32_t finals = 0;
                for (const Store& s : st[0]) finals += s.value == 9999;
                CHECK(finals == static_cast<uint32_t>(__builtin_popcount(lanes)));
            });
        }
    for (uint32_t n : {0u, 1u, 4u}) {
        char nm[64];
        snprintf(nm, sizeof(nm), "cs_break n %u", n);
        run_case(nm, [=] { cs_break(n); });
    }
    for (uint32_t y : {0u, 1u})
        for (uint32_t skip : {9u, 0u, 2u, 4u}) {
            char nm[64];
            snprintf(nm, sizeof(nm), "cs_if_else y %u skip %u", y, skip);
            run_case(nm, [=] { cs_if_else(y, skip); });
        }
    for (uint32_t n : {0u, 1u, 3u})
        for (uint32_t m : {0u, 2u}) {
            char nm[64];
            snprintf(nm, sizeof(nm), "cs_nested n %u m %u", n, m);
            run_case(nm, [=] { cs_nested(n, m); });
        }
    run_case("cs_reduce", [] { cs_reduce(); });
    static const uint32_t kReduce[][3] = {{1, 1, 1}, {64, 1, 1}, {100, 1, 1}, {256, 1, 1}, {8, 8, 4}, {1024, 1, 1}};
    for (const auto& l : kReduce) {
        char nm[64];
        snprintf(nm, sizeof(nm), "shared-reduce %ux%ux%u", l[0], l[1], l[2]);
        run_case(nm, [&] { cs_shared_reduce(l); });
    }
    static const uint32_t kFloat[][3] = {{1, 1, 1}, {64, 1, 1}, {96, 1, 1}, {16, 16, 1}};
    for (const auto& l : kFloat) {
        char nm[64];
        snprintf(nm, sizeof(nm), "shared-float %ux%u", l[0], l[1]);
        run_case(nm, [&] { cs_shared_float(l); });
    }
    if (case_fails) printf("JIT BARRIER TEST FAILED (%d of %d cases)\n", case_fails, cases);
    else printf("JIT BARRIER TEST PASS (%d cases)\n", cases);
    return case_fails != 0;
}
