// Host test of the Adreno ir3 code generator: compute shaders run in the ir3 emulator and the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Every shader of the corpus is compiled for a6xx and a7xx, checked for canonical decoding, disassembly and
// cs::emit acceptance, then run on several workgroup sizes with random inputs. Integer results have to match
// the interpreter bit for bit, float results within the tolerance of each case. Usage: ir3_cg_test [seed]
// IR3_DUMP=name prints the disassembly of the shaders whose name contains it.

#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "drivers/qcom-adreno/cs.h"
#include "drivers/qcom-adreno/ir3_cg.h"
#include "drivers/qcom-adreno/test/ir3_emu.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace usr { // the allocator of gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace S = gpu::shader;
namespace ip = gpu::shader::interp;
namespace ir3 = fb::adreno::ir3;
using S::File;
using S::Module;
using S::Op;
using S::Sem;
using S::Stage;

namespace {

int fails = 0;
uint64_t checks = 0, shaders = 0, invocations = 0, emu_instrs = 0, divergent = 0;
uint32_t max_parked = 0;

void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++fails;
        if (fails < 40) std::printf("FAIL %s\n", what.c_str());
    }
}

// Comparison of an output buffer
struct Tol {
    bool floats = false;
    uint32_t ulps = 0;
    float abs = 0, rel = 0;
};

struct Buf {
    uint8_t binding = 0;
    uint32_t bytes_per_inv = 0;
    int32_t extra = 0; // size: invocations * bytes_per_inv + extra
    std::function<uint32_t(std::mt19937&, uint32_t)> init; // value of dword i; nullptr: zero
    bool out = false;
    Tol tol;
};

struct CbufData {
    uint16_t binding;
    std::vector<uint32_t> words;
};

struct Case {
    std::string name;
    std::string glsl;               // with LOCAL for the layout, or empty
    std::function<void(Module&, const uint32_t*)> build; // direct IR for a local size
    std::vector<Buf> bufs;
    std::vector<CbufData> cbufs;
    std::vector<std::array<uint32_t, 3>> locals;
    uint32_t groups[3] = {2, 1, 1};
    const char* expect_fail = nullptr; // compile error text expected on both generations
    // Expected buffers computed on the host instead of by the interpreter, whose JIT cannot resume at a barrier
    // inside a loop (its loop state lives in the native frame)
    std::function<void(const uint32_t* local, std::vector<std::vector<uint8_t>>&)> host;
};

// Random floats of moderate magnitude, with some exact specials, never denormal or NaN
uint32_t rfloat(std::mt19937& r, float range) {
    const uint32_t k = r() % 16;
    if (k == 0) return 0;
    if (k == 1) return 0x80000000u;
    if (k == 2) return std::bit_cast<uint32_t>(r() & 1 ? 1.0f : -1.0f);
    if (k == 3) return std::bit_cast<uint32_t>(static_cast<float>(static_cast<int32_t>(r() % 41) - 20) * 0.5f);
    const float f = std::ldexp(static_cast<float>(r() & 0xffffff) / 16777216.0f + 0.5f, static_cast<int>(r() % 24) - 12);
    const float v = (r() & 1 ? f : -f) * range / 2048.0f;
    return std::bit_cast<uint32_t>(std::fpclassify(v) == FP_SUBNORMAL ? 0.0f : v);
}
uint32_t rint_special(std::mt19937& r) {
    static const uint32_t sp[] = {0, 1, 2, 3, 0xffffffffu, 0xfffffffeu, 0x80000000u, 0x7fffffffu, 0x80000001u, 31, 32, 33, 0x10000, 0xffff, 0x1000000};
    return r() % 3 == 0 ? sp[r() % (sizeof(sp) / sizeof(sp[0]))] : r() % 5 == 0 ? r() % 64 : static_cast<uint32_t>(r());
}

std::string with_local(const std::string& src, const std::array<uint32_t, 3>& l) {
    std::string lay = "layout(local_size_x = " + std::to_string(l[0]) + ", local_size_y = " + std::to_string(l[1]) +
                      ", local_size_z = " + std::to_string(l[2]) + ") in;\n";
    std::string s = src;
    const size_t p = s.find("LOCAL");
    if (p != std::string::npos) s.replace(p, 5, lay);
    return "#version 430\n" + s;
}

bool glsl_module(const std::string& src, Module& out, std::string& err) {
    S::glsl::Options opt;
    opt.max_version = 430;
    opt.compute = opt.storage_buffers = true;
    opt.max_group_invocations = 1024;
    opt.max_shared_bytes = 32768;
    for (unsigned k = 0; k < 3; ++k) opt.max_group_size[k] = 1024, opt.max_group_count[k] = 65535;
    opt.max_storage_blocks[static_cast<unsigned>(Stage::kCompute)] = 16;
    opt.max_combined_storage_blocks = opt.max_storage_bindings = opt.max_shader_outputs = 16;
    opt.max_storage_block_size = 1u << 27;
    auto sh = std::make_unique<S::glsl::Shader>();
    auto p = std::make_unique<S::glsl::Program>();
    if (!S::glsl::compile(Stage::kCompute, src.data(), src.size(), opt, *sh)) {
        err = sh->log.data() ? sh->log.data() : "compile failed";
        return false;
    }
    if (!S::glsl::link_compute(*sh, *p)) {
        err = p->log.data() ? p->log.data() : "link failed";
        return false;
    }
    if (!out.copy_header(p->vs) || !out.code.copy_from(p->vs.code)) {
        err = "out of memory";
        return false;
    }
    return true;
}

// The reference: the IR interpreter, 4 invocations per run as in sw_compute.cc, all of a workgroup up to each barrier
struct RefMem {
    std::vector<std::vector<uint8_t>>* bufs; // by binding
    std::vector<uint8_t>* shared;
};

uint8_t* dword(std::vector<uint8_t>& b, uint32_t a) { return (a & 3) || uint64_t{a} + 4 > b.size() ? nullptr : b.data() + a; }

void ref_mem(void* user, const ip::MemReq& q) {
    RefMem& m = *static_cast<RefMem*>(user);
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        if (!(q.lanes >> l & 1)) continue;
        std::vector<uint8_t>& b = q.op == Op::kLdG || q.op == Op::kStG ? (*m.bufs)[q.unit] : *m.shared;
        const bool st = q.op == Op::kStG || q.op == Op::kStS;
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(q.mask >> c & 1)) continue;
            uint8_t* p = dword(b, q.src[0]->v[0][l] + 4 * c);
            if (st) {
                if (p) std::memcpy(p, &q.src[1]->v[c][l], 4);
            } else {
                uint32_t v = 0;
                if (p) std::memcpy(&v, p, 4);
                q.dst->v[c][l] = v;
            }
        }
    }
}

bool reference(const Module& m, const Case& cs, std::vector<std::vector<uint8_t>>& bufs, std::string& err) {
    ip::Program* prog = ip::create(m);
    if (!prog) {
        err = "interp create failed";
        return false;
    }
    const ip::Info& inf = ip::info(prog);
    int32_t in_local = -1, in_group = -1, in_num = -1, in_global = -1, in_index = -1;
    for (uint32_t i = 0; i < inf.inputs; ++i) {
        const Sem s = ip::input(prog, i).sem;
        const int32_t v = static_cast<int32_t>(i);
        if (s == Sem::kLocalId) in_local = v;
        else if (s == Sem::kGroupId) in_group = v;
        else if (s == Sem::kNumGroups) in_num = v;
        else if (s == Sem::kGlobalId) in_global = v;
        else if (s == Sem::kLocalIndex) in_index = v;
    }
    const uint32_t* ls = m.local_size;
    const uint32_t n = ls[0] * ls[1] * ls[2], chunks = (n + ip::kLanes - 1) / ip::kLanes;
    std::vector<uint8_t> shared(m.shared_bytes);
    RefMem rm{&bufs, &shared};
    ip::Machine mach;
    auto bind = [&]() {
        if (!mach.bind(prog)) return false;
        for (const CbufData& c : cs.cbufs) mach.set_cbuf(c.binding, reinterpret_cast<const uint8_t*>(c.words.data()), c.words.size() * 4);
        mach.set_mem(ref_mem, &rm);
        return true;
    };
    std::vector<std::unique_ptr<ip::Machine::Context>> ctx(chunks);
    std::vector<uint8_t> done(chunks);
    uint32_t g3[3];
    bool ok = true;
    for (g3[2] = 0; g3[2] < cs.groups[2] && ok; ++g3[2])
        for (g3[1] = 0; g3[1] < cs.groups[1] && ok; ++g3[1])
            for (g3[0] = 0; g3[0] < cs.groups[0] && ok; ++g3[0]) {
                // Shared memory starts undefined: the corpus never reads it before writing
                std::fill(shared.begin(), shared.end(), 0x5a);
                auto inputs = [&](uint32_t chunk) {
                    uint32_t mask = 0;
                    for (uint32_t g = 0; g < 1; ++g)
                        for (uint32_t l = 0; l < ip::kLanes; ++l) {
                            const uint32_t k = chunk * ip::kLanes + l;
                            if (k < n) mask |= 1u << (g * ip::kLanes + l);
                            const uint32_t i = k < n ? k : n - 1;
                            const uint32_t id[3] = {i % ls[0], i / ls[0] % ls[1], i / (ls[0] * ls[1])};
                            for (uint32_t c = 0; c < 3; ++c) {
                                if (in_local >= 0) mach.in(in_local, 0, g)->v[c][l] = id[c];
                                if (in_group >= 0) mach.in(in_group, 0, g)->v[c][l] = g3[c];
                                if (in_num >= 0) mach.in(in_num, 0, g)->v[c][l] = cs.groups[c];
                                if (in_global >= 0) mach.in(in_global, 0, g)->v[c][l] = g3[c] * ls[c] + id[c];
                            }
                            if (in_index >= 0) mach.in(in_index, 0, g)->v[0][l] = i;
                        }
                    return mask;
                };
                if (!inf.barrier) {
                    for (uint32_t c = 0; c < chunks; ++c) {
                        if (!bind()) return ip::destroy(prog), err = "bind", false;
                        const uint32_t mask = inputs(c);
                        if (mach.run(mask, false) != mask) ok = false;
                    }
                    continue;
                }
                if (!bind()) return ip::destroy(prog), err = "bind", false;
                for (uint32_t c = 0; c < chunks; ++c) {
                    ctx[c] = std::make_unique<ip::Machine::Context>();
                    if (!mach.fork(*ctx[c])) return ip::destroy(prog), err = "fork", false;
                }
                for (uint32_t c = 0; c < chunks; ++c) {
                    mach.swap(*ctx[c]);
                    const uint32_t mask = inputs(c);
                    mach.start(mask, false, true);
                    done[c] = mach.resume();
                    mach.swap(*ctx[c]);
                }
                for (bool left = true; left;) {
                    left = false;
                    for (uint32_t c = 0; c < chunks; ++c) {
                        if (done[c]) continue;
                        mach.swap(*ctx[c]);
                        done[c] = mach.resume();
                        mach.swap(*ctx[c]);
                        left |= !done[c];
                    }
                }
            }
    ip::destroy(prog);
    if (!ok) err = "interp did not complete";
    return ok;
}

uint32_t ulp_dist(uint32_t a, uint32_t b) {
    auto key = [](uint32_t x) { return x & 0x80000000u ? 0x80000000u - (x & 0x7fffffffu) : 0x80000000u + x; };
    const uint32_t ka = key(a), kb = key(b);
    return ka > kb ? ka - kb : kb - ka;
}

bool same(uint32_t got, uint32_t want, const Tol& t) {
    if (got == want) return true;
    if (!t.floats) return false;
    const float g = std::bit_cast<float>(got), w = std::bit_cast<float>(want);
    if (std::isnan(g) && std::isnan(w)) return true;
    // flushed denormals
    const bool gz = g == 0 || std::fpclassify(g) == FP_SUBNORMAL, wz = w == 0 || std::fpclassify(w) == FP_SUBNORMAL;
    if (gz && wz) return true;
    if (std::isinf(g) || std::isinf(w)) return false;
    if (ulp_dist(got, want) <= t.ulps) return true;
    const float d = std::fabs(g - w);
    return d <= t.abs || d <= t.rel * std::fabs(w);
}

std::string disasm(const ir3::Compiled& c, ir3::Gen gen) {
    gpu::Vec<char> t;
    ir3::disasm_words(c.words.data(), c.instrs, gen, t);
    return std::string(t.data(), t.size());
}

void run_case(const Case& cs, uint32_t seed) {
    const char* only = std::getenv("IR3_ONLY");
    if (only && cs.name.find(only) == std::string::npos) return;
    if (std::getenv("IR3_VERBOSE")) std::printf("%s\n", cs.name.c_str());
    for (const auto& l : cs.locals) {
        const std::string tag = cs.name + " " + std::to_string(l[0]) + "x" + std::to_string(l[1]) + "x" + std::to_string(l[2]);
        Module m;
        std::string err;
        if (!cs.glsl.empty()) {
            const bool ok = glsl_module(with_local(cs.glsl, l), m, err);
            check(ok, tag + ": glsl: " + err);
            if (!ok) continue;
        } else {
            m.stage = Stage::kCompute;
            for (uint32_t k = 0; k < 3; ++k) m.local_size[k] = l[k];
            cs.build(m, l.data());
            check(!m.failed() && S::validate(m), tag + ": invalid module");
        }
        ++shaders;
        if (const char* ir = std::getenv("IR3_IR"); ir && std::strstr(tag.c_str(), ir)) {
            std::vector<char> t(1 << 20);
            const size_t len = S::dump(m, t.data(), t.size());
            std::printf("== %s IR\n%.*s\n", tag.c_str(), static_cast<int>(len), t.data());
        }
        const uint32_t n = l[0] * l[1] * l[2], total = n * cs.groups[0] * cs.groups[1] * cs.groups[2];
        std::mt19937 rng(seed * 7919u + static_cast<uint32_t>(std::hash<std::string>{}(tag)));
        std::vector<std::vector<uint8_t>> init(256);
        for (const Buf& b : cs.bufs) {
            std::vector<uint8_t>& d = init[b.binding];
            d.resize(static_cast<size_t>(int64_t{total} * b.bytes_per_inv + b.extra));
            for (uint32_t i = 0; i < d.size() / 4; ++i) {
                const uint32_t v = b.init ? b.init(rng, i) : 0;
                std::memcpy(d.data() + 4 * i, &v, 4);
            }
        }
        std::vector<std::vector<uint8_t>> ref = init;
        if (cs.host) {
            cs.host(l.data(), ref);
        } else if (!cs.expect_fail) {
            const bool ok = reference(m, cs, ref, err);
            check(ok, tag + ": reference: " + err);
            if (!ok) continue;
        }
        for (ir3::Gen gen : {ir3::Gen::kA7xx, ir3::Gen::kA6xx}) {
            const std::string gt = tag + (gen == ir3::Gen::kA7xx ? " a7xx" : " a6xx");
            ir3::Compiled c;
            const char* e = nullptr;
            const bool ok = ir3::compile(m, gen, c, &e);
            if (cs.expect_fail) {
                check(!ok && e && std::strstr(e, cs.expect_fail), gt + ": expected failure '" + cs.expect_fail + "', got " + (ok ? "success" : e ? e : "?"));
                continue;
            }
            check(ok, gt + ": compile: " + (e ? e : "?"));
            if (!ok) continue;
            const char* dump = std::getenv("IR3_DUMP");
            if (dump && std::strstr(gt.c_str(), dump))
                std::printf("== %s: %u instrs, %u regs, branchstack %u, constlen %u\n%s", gt.c_str(), c.instrs, c.prog.full_regs,
                            c.prog.branchstack, c.prog.constlen, disasm(c, gen).c_str());
            // Encoding: padded, canonical, printable
            check(c.words.size() == size_t{c.prog.instrlen} * fb::adreno::cs::kInstrUnit * 2, gt + ": padding");
            ir3emu::Emu emu;
            check(emu.load(c.words.data(), c.words.size() / 2, gen, err), gt + ": decode: " + err);
            for (const ir3::Instr& in : emu.code()) {
                gpu::Vec<char> t;
                check(ir3::disasm(in, gen, t), gt + ": disassembly of " + ir3::op_name(in.op));
            }
            // Command stream
            gpu::Vec<uint32_t> consts;
            std::vector<uint64_t> iova(c.sbufs.size()), bytes(c.sbufs.size());
            std::vector<ir3emu::Buffer> ebufs;
            std::vector<std::vector<uint8_t>> mem = init;
            for (size_t i = 0; i < c.sbufs.size(); ++i) {
                iova[i] = 0x1'0000'0000ull * (i + 1) + 0x40 * i;
                bytes[i] = mem[c.sbufs[i].binding].size();
                ebufs.push_back({iova[i], &mem[c.sbufs[i].binding]});
            }
            std::vector<const uint8_t*> cb(c.cbufs.size());
            std::vector<uint32_t> cbb(c.cbufs.size());
            for (size_t i = 0; i < c.cbufs.size(); ++i)
                for (const CbufData& d : cs.cbufs)
                    if (d.binding == c.cbufs[i].binding)
                        cb[i] = reinterpret_cast<const uint8_t*>(d.words.data()), cbb[i] = static_cast<uint32_t>(d.words.size() * 4);
            ir3::ConstInputs ci;
            ci.cbuf = cb.data(), ci.cbuf_bytes = cbb.data(), ci.sbuf_iova = iova.data(), ci.sbuf_bytes = bytes.data();
            for (uint32_t k = 0; k < 3; ++k) ci.groups[k] = cs.groups[k];
            check(ir3::fill_consts(c, ci, consts), gt + ": fill_consts");
            {
                fb::adreno::cs::Program p = c.prog;
                p.iova = 0x80000;
                fb::adreno::cs::Dispatch d;
                for (uint32_t k = 0; k < 3; ++k) d.local[k] = l[k], d.groups[k] = cs.groups[k];
                d.consts = consts.data(), d.const_vec4 = c.const_vec4;
                gpu::Vec<uint32_t> ib;
                check(fb::adreno::cs::emit(ib, p, d), gt + ": cs::emit rejects the program");
            }
            // Emulation
            std::vector<uint32_t> cw(consts.data(), consts.data() + consts.size());
            cw.resize(size_t{c.prog.constlen} * 4, 0xdeadbeefu);
            std::vector<uint8_t> shared(m.shared_bytes);
            bool run_ok = true;
            uint32_t g3[3];
            ir3emu::Stats st;
            for (g3[2] = 0; g3[2] < cs.groups[2] && run_ok; ++g3[2])
                for (g3[1] = 0; g3[1] < cs.groups[1] && run_ok; ++g3[1])
                    for (g3[0] = 0; g3[0] < cs.groups[0] && run_ok; ++g3[0]) {
                        for (uint8_t& b : shared) b = static_cast<uint8_t>(rng());
                        ir3emu::Group g;
                        g.consts = &cw, g.constlen = c.prog.constlen, g.full_regs = c.prog.full_regs;
                        g.branchstack = c.prog.branchstack;
                        for (uint32_t k = 0; k < 3; ++k) g.local[k] = l[k], g.id[k] = g3[k];
                        g.local_id_reg = c.prog.local_id_reg, g.wg_id_reg = c.prog.wg_id_const;
                        g.buffers = ebufs, g.shared = &shared;
                        g.seed = rng();
                        run_ok = emu.run(g, st, err);
                    }
            check(run_ok, gt + ": emulation: " + err);
            if (!run_ok) {
                if (!dump) std::printf("%s", disasm(c, gen).c_str());
                continue;
            }
            invocations += total, emu_instrs += st.instrs, divergent += st.divergent;
            if (st.max_parked > max_parked) max_parked = st.max_parked;
            for (const Buf& b : cs.bufs) {
                if (!b.out) continue;
                const std::vector<uint8_t>& got = mem[b.binding];
                const std::vector<uint8_t>& want = ref[b.binding];
                uint32_t bad = 0, first = 0, gv = 0, wv = 0;
                for (uint32_t i = 0; i < got.size() / 4; ++i) {
                    uint32_t x, y;
                    std::memcpy(&x, got.data() + 4 * i, 4);
                    std::memcpy(&y, want.data() + 4 * i, 4);
                    ++checks;
                    if (!same(x, y, b.tol)) {
                        if (!bad++) first = i, gv = x, wv = y;
                    }
                }
                if (bad) {
                    ++fails;
                    std::printf("FAIL %s: buffer %u: %u mismatches, first dword %u: %08x (%g), want %08x (%g)\n", gt.c_str(), b.binding, bad,
                                first, gv, std::bit_cast<float>(gv), wv, std::bit_cast<float>(wv));
                }
            }
        }
    }
}

// Corpus ------------------------------------------------------------------------------------------

const char* kGid =
    "uint gid() { uint n = gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z;\n"
    "  return gl_LocalInvocationIndex + n * (gl_WorkGroupID.x + gl_NumWorkGroups.x * (gl_WorkGroupID.y + gl_NumWorkGroups.y * gl_WorkGroupID.z)); }\n";

Buf in_buf(uint8_t binding, uint32_t bpi, std::function<uint32_t(std::mt19937&, uint32_t)> f, int32_t extra = 0) {
    Buf b;
    b.binding = binding, b.bytes_per_inv = bpi, b.init = std::move(f), b.extra = extra;
    return b;
}
Buf out_buf(uint8_t binding, uint32_t bpi, Tol t = {}, int32_t extra = 0) {
    Buf b;
    b.binding = binding, b.bytes_per_inv = bpi, b.out = true, b.tol = t, b.extra = extra;
    b.init = [](std::mt19937& r, uint32_t) { return static_cast<uint32_t>(r()); };
    return b;
}

const std::vector<std::array<uint32_t, 3>> kSizes = {{1, 1, 1}, {8, 1, 1}, {64, 1, 1}, {100, 1, 1}, {16, 4, 2}, {256, 1, 1}};

std::vector<Case> corpus() {
    std::vector<Case> v;
    auto fl = [](float range) { return [range](std::mt19937& r, uint32_t) { return rfloat(r, range); }; };
    auto ints = [](std::mt19937& r, uint32_t) { return rint_special(r); };
    {
        Case c;
        c.name = "float-alu";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { vec4 v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { vec4 v[]; } o;\n"
                 "void main() { uint i = gid(); vec4 x = a.v[3u * i], y = a.v[3u * i + 1u], z = a.v[3u * i + 2u];\n"
                 "  uint b = 16u * i;\n"
                 "  o.v[b] = x + y; o.v[b + 1u] = x * y; o.v[b + 2u] = x - y; o.v[b + 3u] = x * y + z;\n"
                 "  o.v[b + 4u] = min(x, y); o.v[b + 5u] = max(x, y); o.v[b + 6u] = abs(x) - y; o.v[b + 7u] = -x * y;\n"
                 "  o.v[b + 8u] = floor(x * 3.7); o.v[b + 9u] = ceil(x * 3.7); o.v[b + 10u] = trunc(x * 3.7); o.v[b + 11u] = roundEven(x * 2.0);\n"
                 "  o.v[b + 12u] = fract(x * 3.7); o.v[b + 13u] = sign(x); o.v[b + 14u] = clamp(x, 0.0, 1.0); o.v[b + 15u] = mix(x, y, z) + dot(x, y);\n"
                 "}\n";
        // mad and dot may be fused or not in the interpreter: absolute slack for cancellation
        c.bufs = {in_buf(0, 48, fl(100.0f)), out_buf(1, 256, Tol{true, 2, 1e-2f, 1e-5f})};
        c.locals = kSizes;
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "float-sfu";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { vec4 v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { vec4 v[]; } o;\n"
                 "void main() { uint i = gid(); vec4 x = a.v[2u * i], y = a.v[2u * i + 1u]; uint b = 10u * i;\n"
                 "  o.v[b] = 1.0 / x; o.v[b + 1u] = inversesqrt(abs(x) + 0.5); o.v[b + 2u] = sqrt(abs(x));\n"
                 "  o.v[b + 3u] = exp2(clamp(x, -30.0, 30.0)); o.v[b + 4u] = log2(abs(x) + 0.25); o.v[b + 5u] = sin(x);\n"
                 "  o.v[b + 6u] = cos(x); o.v[b + 7u] = pow(abs(x) + 0.5, clamp(y, -4.0, 4.0)); o.v[b + 8u] = x / (abs(y) + 1.0);\n"
                 "  o.v[b + 9u] = clamp(sqrt(abs(y)) * 0.25, 0.0, 1.0); }\n";
        c.bufs = {in_buf(0, 32, fl(50.0f)), out_buf(1, 160, Tol{true, 8, 2e-5f, 2e-4f})};
        c.locals = {{1, 1, 1}, {64, 1, 1}, {100, 1, 1}, {8, 8, 1}};
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "compare-select";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { vec4 v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { uvec4 v[]; } o;\n"
                 "void main() { uint i = gid(); vec4 x = a.v[2u * i], y = a.v[2u * i + 1u]; uint b = 6u * i;\n"
                 "  o.v[b] = uvec4(lessThan(x, y)) + 2u * uvec4(lessThanEqual(x, y)) + 4u * uvec4(equal(x, y)) + 8u * uvec4(notEqual(x, y));\n"
                 "  o.v[b + 1u] = uvec4(greaterThan(x, y)) + 2u * uvec4(greaterThanEqual(x, y));\n"
                 "  o.v[b + 2u] = floatBitsToUint(mix(x, y, lessThan(x, y))); o.v[b + 3u] = floatBitsToUint(step(x, y));\n"
                 "  o.v[b + 4u] = uvec4(any(lessThan(x, y)), all(lessThan(x, y)), x.x < y.y && x.z > 0.0, x.y >= y.x || x.w < 0.0);\n"
                 "  o.v[b + 5u] = floatBitsToUint(x.x > y.x ? x : -y); }\n";
        c.bufs = {in_buf(0, 32, fl(4.0f)), out_buf(1, 96)};
        c.locals = {{1, 1, 1}, {64, 1, 1}, {33, 3, 1}};
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "int-alu";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { ivec4 v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { ivec4 v[]; } o;\n"
                 "void main() { uint i = gid(); ivec4 x = a.v[2u * i], y = a.v[2u * i + 1u]; uvec4 ux = uvec4(x), uy = uvec4(y);\n"
                 "  uint b = 12u * i;\n"
                 "  o.v[b] = x + y; o.v[b + 1u] = x - y; o.v[b + 2u] = x * y; o.v[b + 3u] = -x + abs(y);\n"
                 "  o.v[b + 4u] = min(x, y) ^ max(x, y); o.v[b + 5u] = ivec4(min(ux, uy) + 3u * max(ux, uy));\n"
                 "  o.v[b + 6u] = x << y; o.v[b + 7u] = x >> y; o.v[b + 8u] = ivec4(ux >> uy);\n"
                 "  o.v[b + 9u] = (x & y) | (~x ^ 1234567); o.v[b + 10u] = ivec4(lessThan(x, y)) * 3 + ivec4(lessThan(ux, uy));\n"
                 "  o.v[b + 11u] = x * 7 + y * -300 + (x << 3) + 1000000; }\n";
        c.bufs = {in_buf(0, 32, ints), out_buf(1, 192)};
        c.locals = kSizes;
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "int-div";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { ivec4 v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { ivec4 v[]; } o;\n"
                 "void main() { uint i = gid(); ivec4 x = a.v[2u * i], y = a.v[2u * i + 1u]; uvec4 ux = uvec4(x), uy = uvec4(y);\n"
                 "  uint b = 4u * i;\n"
                 "  o.v[b] = x / y; o.v[b + 1u] = x % y; o.v[b + 2u] = ivec4(ux / uy); o.v[b + 3u] = ivec4(ux % uy); }\n";
        c.bufs = {in_buf(0, 32, [](std::mt19937& r, uint32_t k) {
                      const uint32_t v = rint_special(r);
                      // divisors: also small ones and ones close to the dividend
                      return (k / 4) % 2 && r() % 4 == 0 ? r() % 300 + 1 : v;
                  }),
                  out_buf(1, 64)};
        c.locals = kSizes;
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "convert";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { vec4 f[]; } a;\n"
                 "layout(std430, binding = 1) readonly buffer J { ivec4 v[]; } b;\n"
                 "layout(std430, binding = 2) writeonly buffer O { uvec4 v[]; } o;\n"
                 "void main() { uint i = gid(); vec4 f = a.f[i]; ivec4 n = b.v[i]; uint k = 4u * i;\n"
                 "  o.v[k] = uvec4(ivec4(f)); o.v[k + 1u] = uvec4(f); o.v[k + 2u] = floatBitsToUint(vec4(n));\n"
                 "  o.v[k + 3u] = floatBitsToUint(vec4(uvec4(n))); }\n";
        c.bufs = {in_buf(0, 16, [](std::mt19937& r, uint32_t) {
                      const uint32_t k = r() % 8;
                      if (k == 0) return std::bit_cast<uint32_t>(r() & 1 ? 2147483648.0f : -2147483648.0f);
                      if (k == 1) return std::bit_cast<uint32_t>(r() & 1 ? 4294967296.0f : 4294967040.0f);
                      if (k == 2) return std::bit_cast<uint32_t>(r() & 1 ? INFINITY : -INFINITY);
                      if (k == 3) return std::bit_cast<uint32_t>(r() & 1 ? 2147483520.0f : -0.75f);
                      return rfloat(r, 6e9f);
                  }),
                  in_buf(1, 16, ints), out_buf(2, 64)};
        c.locals = {{1, 1, 1}, {64, 1, 1}, {100, 1, 1}};
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "nested-loops";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { uvec4 v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { uvec4 v[]; } o;\n"
                 "void main() { uvec4 d = a.v[gid()]; uint n = d.x % 19u, m = d.y % 11u, acc = d.z, cnt = 0u;\n"
                 "  for (uint k = 0u; k < n; ++k) {\n"
                 "    if ((k & 3u) == 1u) continue;\n"
                 "    for (uint j = 0u; j < m; ++j) {\n"
                 "      if (j == k) break;\n"
                 "      if (((acc >> 3) & 7u) == 5u) { cnt += 2u; continue; }\n"
                 "      acc = acc * 31u + (j ^ k); ++cnt;\n"
                 "    }\n"
                 "    uint w = 0u; while (w < (d.w & 7u)) { acc += w * k; if (acc % 13u == 0u) break; ++w; }\n"
                 "    if (acc > 0xc0000000u && (k & 1u) == 0u) break;\n"
                 "  }\n"
                 "  o.v[gid()] = uvec4(acc, cnt, n, m); }\n";
        c.bufs = {in_buf(0, 16, [](std::mt19937& r, uint32_t) { return static_cast<uint32_t>(r()); }), out_buf(1, 16)};
        c.locals = kSizes;
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "divergent-if";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { uvec4 v[]; } a;\n"
                 "layout(std430, binding = 1) buffer O { uvec4 v[]; } o;\n"
                 "void main() { uint i = gid(); uvec4 d = a.v[i]; uint x = d.x, r = 0u;\n"
                 "  if ((x & 1u) != 0u) {\n"
                 "    if ((x & 2u) != 0u) r = d.y * 3u; else { r = d.z + 7u; if ((x & 4u) != 0u) { o.v[i] = uvec4(1u, r, 0u, 0u); return; } }\n"
                 "    if ((x & 16u) != 0u) r ^= 0x5555u;\n"
                 "  } else if ((x & 8u) != 0u) { r = d.w; if ((x & 32u) != 0u) { r += 1u; } else if ((x & 64u) != 0u) { r += 2u; } else { r += 3u; } }\n"
                 "  else r = x / 3u;\n"
                 "  if (r > 0x80000000u) { o.v[i] = uvec4(2u, r, d.x, 0u); return; }\n"
                 "  o.v[i] = uvec4(3u, r, d.y, x & 127u); }\n";
        c.bufs = {in_buf(0, 16, [](std::mt19937& r, uint32_t) { return static_cast<uint32_t>(r()); }), out_buf(1, 16)};
        c.locals = kSizes;
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "loop-return";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { uvec4 v[]; } a;\n"
                 "layout(std430, binding = 1) buffer O { uvec4 v[]; } o;\n"
                 "void main() { uint i = gid(); uvec4 d = a.v[i]; uint s = 0u;\n"
                 "  for (uint k = 0u; k < 40u; ++k) { s += (d.x >> (k & 31u)) & 3u;\n"
                 "    if (s > (d.y & 63u)) { o.v[i] = uvec4(k, s, 1u, 0u); return; }\n"
                 "    if (k == (d.z & 31u)) break; }\n"
                 "  o.v[i] = uvec4(s, 0u, 2u, d.w); }\n";
        c.bufs = {in_buf(0, 16, [](std::mt19937& r, uint32_t) { return static_cast<uint32_t>(r()); }), out_buf(1, 16)};
        c.locals = kSizes;
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "shared-reduce";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { uint v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { uint v[]; } o;\n"
                 "shared uint s[1024];\n"
                 "void main() { uint l = gl_LocalInvocationIndex, n = gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z;\n"
                 "  s[l] = a.v[gid()]; barrier();\n"
                 "  for (uint w = 1u; w < n; w *= 2u) { uint t = 0u; if ((l % (2u * w)) == 0u && l + w < n) t = s[l + w];\n"
                 "    barrier(); if ((l % (2u * w)) == 0u) s[l] += t; barrier(); }\n"
                 "  o.v[gid()] = s[0] + s[n - 1u - l] * 3u; }\n";
        c.bufs = {in_buf(0, 4, [](std::mt19937& r, uint32_t) { return static_cast<uint32_t>(r()); }), out_buf(1, 4)};
        c.locals = {{1, 1, 1}, {64, 1, 1}, {100, 1, 1}, {256, 1, 1}, {8, 8, 4}, {1024, 1, 1}};
        // s[j] ends as the sum of the inputs j .. j + 2^ctz(j) - 1 of its workgroup, s[0] as the sum of all
        c.host = [](const uint32_t* l, std::vector<std::vector<uint8_t>>& b) {
            const uint32_t n = l[0] * l[1] * l[2];
            auto in = [&](uint32_t i) { uint32_t v; std::memcpy(&v, b[0].data() + 4 * i, 4); return v; };
            for (uint32_t g = 0; g < 2; ++g) {
                std::vector<uint32_t> s(n);
                for (uint32_t j = 0; j < n; ++j) {
                    const uint32_t span = j ? 1u << __builtin_ctz(j) : n;
                    for (uint32_t k = j; k < j + span && k < n; ++k) s[j] += in(g * n + k);
                }
                for (uint32_t li = 0; li < n; ++li) {
                    const uint32_t v = s[0] + s[n - 1 - li] * 3u;
                    std::memcpy(b[1].data() + 4 * (g * n + li), &v, 4);
                }
            }
        };
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "shared-float";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { vec4 v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { vec4 v[]; } o;\n"
                 "shared vec4 s[256];\n"
                 "void main() { uint l = gl_LocalInvocationIndex, n = gl_WorkGroupSize.x * gl_WorkGroupSize.y;\n"
                 "  s[l] = a.v[gid()] * 2.0; memoryBarrierShared(); barrier();\n"
                 "  vec4 t = s[(l * 7u + 3u) % n] + s[n - 1u - l].wzyx; barrier(); s[l] = t; barrier();\n"
                 "  o.v[gid()] = s[(l + 1u) % n] - t; }\n";
        c.bufs = {in_buf(0, 16, fl(100.0f)), out_buf(1, 16, Tol{true, 1, 0, 0})};
        c.locals = {{1, 1, 1}, {64, 1, 1}, {96, 1, 1}, {16, 16, 1}};
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "ids";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) writeonly buffer O { uvec4 v[]; } o;\n"
                 "void main() { uint i = 4u * gid(); o.v[i] = uvec4(gl_LocalInvocationID, gl_LocalInvocationIndex);\n"
                 "  o.v[i + 1u] = uvec4(gl_WorkGroupID, 7u); o.v[i + 2u] = uvec4(gl_NumWorkGroups, gl_WorkGroupSize.x);\n"
                 "  o.v[i + 3u] = uvec4(gl_GlobalInvocationID, gl_GlobalInvocationID.x * 3u + gl_GlobalInvocationID.z); }\n";
        c.bufs = {out_buf(0, 64)};
        c.locals = {{1, 1, 1}, {4, 2, 3}, {64, 1, 1}, {7, 5, 3}};
        c.groups[0] = 2, c.groups[1] = 3, c.groups[2] = 2;
        v.push_back(std::move(c));
    }
    {
        Case c;
        c.name = "local-array";
        c.glsl = std::string("LOCAL") + kGid +
                 "layout(std430, binding = 0) readonly buffer I { uvec4 v[]; } a;\n"
                 "layout(std430, binding = 1) writeonly buffer O { uvec4 v[]; } o;\n"
                 "void main() { uvec4 d = a.v[gid()]; uint t[10];\n"
                 "  for (uint k = 0u; k < 10u; ++k) t[k] = d.x * k + d.y;\n"
                 "  for (uint k = 0u; k < 6u; ++k) t[(d.z + k * 3u) % 10u] ^= d.w >> k;\n"
                 "  uint s = 0u; for (uint k = 0u; k < 10u; ++k) s = s * 33u + t[(k * 7u + d.x) % 10u];\n"
                 "  o.v[gid()] = uvec4(s, t[d.y % 10u], t[9], t[0]); }\n";
        c.bufs = {in_buf(0, 16, [](std::mt19937& r, uint32_t) { return static_cast<uint32_t>(r()); }), out_buf(1, 16)};
        c.locals = {{1, 1, 1}, {64, 1, 1}, {100, 1, 1}};
        v.push_back(std::move(c));
    }
    // Direct IR: bounds of global and shared memory, unaligned addresses
    {
        Case c;
        c.name = "memory-bounds";
        c.build = [](Module& m, const uint32_t*) {
            m.sbuf(0, false), m.sbuf(1, true), m.sbuf(2, true);
            m.shared_bytes = 60;
            const uint32_t li = m.input(Sem::kLocalIndex), gi = m.input(Sem::kGroupId);
            const uint32_t t = m.temp(8);
            const uint32_t n = m.local_size[0] * m.local_size[1] * m.local_size[2];
            const uint32_t k16 = m.imm_u(16, 4, 32, 64), kn = m.imm_u(n, 0, 0, 0);
            // t0.x = invocation, t1 = its 4 words of control data
            m.emit(Op::kIMul, S::rdst(t, 1), S::isrc(gi, S::swz_rep(0)), S::msrc(kn, S::swz_rep(0)));
            m.emit(Op::kIAdd, S::rdst(t, 1), S::rsrc(t, S::swz_rep(0)), S::isrc(li, S::swz_rep(0)));
            m.emit(Op::kIMul, S::rdst(t, 2), S::rsrc(t, S::swz_rep(0)), S::msrc(k16, S::swz_rep(0)));
            m.emit(Op::kLdG, S::rdst(t + 1), S::rsrc(t, S::swz_rep(1))).unit = 0;
            // loads at random addresses from buffer 0: out of range and unaligned give 0
            m.emit(Op::kLdG, S::rdst(t + 2), S::rsrc(t + 1, S::swz_rep(0))).unit = 0;
            m.emit(Op::kIMul, S::rdst(t, 4), S::rsrc(t, S::swz_rep(0)), S::msrc(k16, S::swz_rep(3)));
            m.emit(Op::kStG, S::Dst{File::kNone, 0xf, false, 0, 0, S::kNoRel}, S::rsrc(t, S::swz_rep(2)), S::rsrc(t + 2)).unit = 2;
            // a store of its own slot in buffer 1 at an offset that may be unaligned or beyond the end
            m.emit(Op::kAnd, S::rdst(t + 3, 1), S::rsrc(t + 1, S::swz_rep(1)), S::msrc(m.imm_u(7, 0, 0, 0), S::swz_rep(0)));
            m.emit(Op::kIAdd, S::rdst(t + 3, 1), S::rsrc(t + 3, S::swz_rep(0)), S::rsrc(t, S::swz_rep(2)));
            m.emit(Op::kStG, S::Dst{File::kNone, 0x3, false, 0, 0, S::kNoRel}, S::rsrc(t + 3, S::swz_rep(0)), S::rsrc(t + 1, S::swz(2, 3, 0, 0))).unit = 1;
            // shared memory: each invocation stores to and loads from addresses only it uses or beyond the end
            m.emit(Op::kAnd, S::rdst(t + 4, 1), S::rsrc(t + 1, S::swz_rep(2)), S::msrc(m.imm_u(3, 0, 0, 0), S::swz_rep(0)));
            m.emit(Op::kIMul, S::rdst(t + 4, 2), S::isrc(li, S::swz_rep(0)), S::msrc(k16, S::swz_rep(0)));
            m.emit(Op::kIAdd, S::rdst(t + 4, 2), S::rsrc(t + 4, S::swz_rep(1)), S::rsrc(t + 4, S::swz_rep(0)));
            m.emit(Op::kStS, S::Dst{File::kNone, 0xf, false, 0, 0, S::kNoRel}, S::rsrc(t + 4, S::swz_rep(1)), S::rsrc(t + 1));
            m.emit(Op::kLdS, S::rdst(t + 5), S::rsrc(t + 4, S::swz_rep(1)));
            m.emit(Op::kIAdd, S::rdst(t, 8), S::rsrc(t, S::swz_rep(2)), S::msrc(k16, S::swz_rep(0)));
            m.emit(Op::kStG, S::Dst{File::kNone, 0xf, false, 0, 0, S::kNoRel}, S::rsrc(t, S::swz_rep(3)), S::rsrc(t + 5)).unit = 2;
            m.emit(Op::kIAdd, S::rdst(t, 8), S::rsrc(t, S::swz_rep(3)), S::msrc(k16, S::swz_rep(0)));
            m.emit(Op::kStG, S::Dst{File::kNone, 0xf, false, 0, 0, S::kNoRel}, S::rsrc(t, S::swz_rep(3)), S::rsrc(t + 4)).unit = 2;
        };
        c.bufs = {in_buf(0, 16,
                         [](std::mt19937& r, uint32_t k) {
                             if (k % 4 == 0) return r() % 3 == 0 ? static_cast<uint32_t>(r()) : static_cast<uint32_t>(r() % 1100);
                             return static_cast<uint32_t>(r());
                         }),
                  out_buf(1, 16, {}, 0), out_buf(2, 64, {}, 0)};
        // buffer 1 is short by 6 bytes: the last slot partly falls outside
        c.bufs[1].extra = -6;
        c.locals = {{1, 1, 1}, {3, 1, 1}, {64, 1, 1}};
        v.push_back(std::move(c));
    }
    // Direct IR: constant buffers with relative indices, immediates, modifiers, saturation and a relative temp array
    {
        Case c;
        c.name = "consts-modifiers";
        c.build = [](Module& m, const uint32_t*) {
            m.sbuf(0, false), m.sbuf(1, true);
            m.cbuf(0, 6), m.cbuf(3, 3);
            const uint32_t li = m.input(Sem::kLocalIndex);
            const uint32_t t = m.temp(12);
            m.array(t + 6, 4);
            const uint32_t k = m.imm_u(16, 64, 5, 0), kf = m.imm_f(0.5f, -2.0f, 3.0e5f, 1.0f);
            m.emit(Op::kIMul, S::rdst(t, 1), S::isrc(li, S::swz_rep(0)), S::msrc(k, S::swz_rep(0)));
            m.emit(Op::kLdG, S::rdst(t + 1), S::rsrc(t, S::swz_rep(0))).unit = 0;
            // relative const reads with indices from -3 to 9: out of range read 0
            m.emit(Op::kAnd, S::rdst(t, 2), S::rsrc(t + 1, S::swz_rep(0)), S::msrc(m.imm_u(15, 0, 0, 0), S::swz_rep(0)));
            m.emit(Op::kISub, S::rdst(t, 2), S::rsrc(t, S::swz_rep(1)), S::msrc(m.imm_u(3, 0, 0, 0), S::swz_rep(0)));
            S::Src rc = S::csrc(0, 1, S::swz(3, 2, 1, 0));
            rc.rel = t, rc.rel_comp = 1;
            m.emit(Op::kMov, S::rdst(t + 2), rc);
            S::Src rc3 = S::csrc(3, 0);
            rc3.rel = t, rc3.rel_comp = 1;
            m.emit(Op::kIAdd, S::rdst(t + 2, 3), S::rsrc(t + 2), rc3);
            // float ops on consts, immediates and modifiers, with saturation
            auto f = [&](uint32_t sw) { return S::rsrc(t + 1, sw); };
            S::Inst& a = m.emit(Op::kMad, S::rdst(t + 3), S::neg(f(S::kSwzId)), S::msrc(kf), S::abs(S::csrc(0, 2)));
            (void)a;
            // saturation of NaN is left out: the interpreter keeps it, ir3 (sat) gives 0
            S::Inst& b = m.emit(Op::kAdd, S::rdst(t + 4), S::abs(f(S::swz(2, 0, 0, 2))), S::neg(S::csrc(3, 1)));
            b.dst.sat = true;
            m.emit(Op::kMov, S::rdst(t + 5), S::neg(S::abs(f(S::kSwzId))));
            S::Inst& sl = m.emit(Op::kSel, S::rdst(t + 5, 0xc), f(S::swz_rep(0)), S::neg(S::csrc(0, 0)), S::abs(f(S::kSwzId)));
            (void)sl;
            // relative temp array: writes and reads in and out of range
            m.emit(Op::kMov, S::rdst(t + 6), S::msrc(k));
            m.emit(Op::kMov, S::rdst(t + 7), S::rsrc(t + 1));
            m.emit(Op::kMov, S::rdst(t + 8), S::csrc(0, 4));
            m.emit(Op::kMov, S::rdst(t + 9), S::msrc(kf));
            m.emit(Op::kAnd, S::rdst(t, 4), S::rsrc(t + 1, S::swz_rep(1)), S::msrc(m.imm_u(7, 0, 0, 0), S::swz_rep(0)));
            m.emit(Op::kISub, S::rdst(t, 4), S::rsrc(t, S::swz_rep(2)), S::msrc(m.imm_u(2, 0, 0, 0), S::swz_rep(0)));
            S::Dst rd = S::rdst(t + 6, 0x5);
            rd.rel = t, rd.rel_comp = 2;
            m.emit(Op::kMov, rd, S::rsrc(t + 1, S::swz(2, 2, 3, 3)));
            S::Src rs = S::rsrc(t + 6, S::swz(1, 0, 3, 2));
            rs.rel = t, rs.rel_comp = 0;
            m.emit(Op::kAnd, S::rdst(t, 1), S::rsrc(t + 1, S::swz_rep(3)), S::msrc(m.imm_u(7, 0, 0, 0), S::swz_rep(0)));
            m.emit(Op::kMov, S::rdst(t + 10), rs);
            m.emit(Op::kIMul, S::rdst(t, 8), S::isrc(li, S::swz_rep(0)), S::msrc(m.imm_u(128, 0, 0, 0), S::swz_rep(0)));
            for (uint32_t r = 0; r < 8; ++r) {
                const uint32_t src = r < 4 ? t + 2 + r : r == 4 ? t + 10 : t + 6 + (r - 5);
                m.emit(Op::kStG, S::Dst{File::kNone, 0xf, false, 0, 0, S::kNoRel}, S::rsrc(t, S::swz_rep(3)), S::rsrc(src)).unit = 1;
                m.emit(Op::kIAdd, S::rdst(t, 8), S::rsrc(t, S::swz_rep(3)), S::msrc(k, S::swz_rep(0)));
            }
        };
        c.bufs = {in_buf(0, 16, [](std::mt19937& r, uint32_t k) { return k % 4 == 3 || k % 4 == 1 ? static_cast<uint32_t>(r()) : rfloat(r, 100.0f); }),
                  out_buf(1, 128, Tol{true, 1, 0, 0})};
        std::mt19937 r(5);
        CbufData c0{0, {}}, c3{3, {}};
        for (uint32_t i = 0; i < 24; ++i) c0.words.push_back(rfloat(r, 10.0f));
        for (uint32_t i = 0; i < 10; ++i) c3.words.push_back(rfloat(r, 1e4f)); // last vec4 only partly given
        c.cbufs = {c0, c3};
        c.locals = {{1, 1, 1}, {64, 1, 1}, {77, 1, 1}};
        v.push_back(std::move(c));
    }
    // Register pressure: many values live at once fit; more fail cleanly
    for (uint32_t live : {120u, 420u}) {
        Case c;
        c.name = "pressure-" + std::to_string(live);
        c.build = [live](Module& m, const uint32_t*) {
            m.sbuf(0, false), m.sbuf(1, true);
            const uint32_t li = m.input(Sem::kLocalIndex);
            const uint32_t vecs = live / 4, a = m.temp(), t = m.temp(vecs), s = m.temp();
            const uint32_t k = m.imm_u(16, 1, 0x9e3779b9u, 3);
            m.emit(Op::kIMul, S::rdst(a, 1), S::isrc(li, S::swz_rep(0)), S::msrc(k, S::swz_rep(0)));
            m.emit(Op::kLdG, S::rdst(t), S::rsrc(a, S::swz_rep(0))).unit = 0;
            for (uint32_t i = 1; i < vecs; ++i) {
                m.emit(Op::kIMul, S::rdst(t + i), S::rsrc(t + i - 1, S::swz(1, 2, 3, 0)), S::msrc(k, S::swz_rep(2)));
                m.emit(Op::kIAdd, S::rdst(t + i), S::rsrc(t + i), S::msrc(m.imm_u(i, i * 3, i * 5, i * 7)));
            }
            m.emit(Op::kMov, S::rdst(s), S::rsrc(t));
            for (uint32_t i = vecs; i-- > 1;) m.emit(Op::kXor, S::rdst(s), S::rsrc(s, S::swz(1, 2, 3, 0)), S::rsrc(t + i));
            m.emit(Op::kStG, S::Dst{File::kNone, 0xf, false, 0, 0, S::kNoRel}, S::rsrc(a, S::swz_rep(0)), S::rsrc(s)).unit = 1;
        };
        c.bufs = {in_buf(0, 16, [](std::mt19937& r, uint32_t) { return static_cast<uint32_t>(r()); }), out_buf(1, 16)};
        c.locals = {{64, 1, 1}};
        if (live > 300) c.expect_fail = "out of registers";
        v.push_back(std::move(c));
    }
    // Barrier workgroups whose waves cannot all be resident
    {
        Case c;
        c.name = "occupancy";
        c.build = [](Module& m, const uint32_t*) {
            m.sbuf(0, true);
            const uint32_t li = m.input(Sem::kLocalIndex);
            const uint32_t t = m.temp(30), a = m.temp();
            m.emit(Op::kShl, S::rdst(a, 1), S::isrc(li, S::swz_rep(0)), S::msrc(m.imm_u(2, 0, 0, 0), S::swz_rep(0)));
            m.emit(Op::kLdG, S::rdst(t), S::rsrc(a, S::swz_rep(0))).unit = 0;
            for (uint32_t i = 1; i < 30; ++i) m.emit(Op::kIMul, S::rdst(t + i), S::rsrc(t + i - 1, S::swz(1, 2, 3, 0)), S::rsrc(t + i - 1));
            m.emit(Op::kBarrier);
            for (uint32_t i = 1; i < 30; ++i) m.emit(Op::kXor, S::rdst(t), S::rsrc(t), S::rsrc(t + i));
            m.emit(Op::kStG, S::Dst{File::kNone, 0xf, false, 0, 0, S::kNoRel}, S::rsrc(a, S::swz_rep(0)), S::rsrc(t)).unit = 0;
        };
        c.bufs = {out_buf(0, 16)};
        c.locals = {{1024, 1, 1}};
        c.expect_fail = "out of registers";
        v.push_back(std::move(c));
    }
    return v;
}

// Modules the generator has to refuse
void rejects() {
    auto expect = [](const char* what, Module& m, const char* text) {
        for (ir3::Gen gen : {ir3::Gen::kA7xx, ir3::Gen::kA6xx}) {
            ir3::Compiled c;
            const char* e = nullptr;
            const bool ok = ir3::compile(m, gen, c, &e);
            check(!ok && e && std::strstr(e, text) && c.words.empty(), std::string("reject ") + what + ": " + (ok ? "accepted" : e ? e : "no error"));
        }
    };
    {
        Module m;
        m.stage = Stage::kFragment;
        const uint32_t o = m.output(Sem::kColor);
        m.emit(Op::kMov, S::odst(o), S::msrc(m.imm_f(1, 0, 0, 1)));
        expect("fragment", m, "only compute");
    }
    {
        Module m;
        m.stage = Stage::kCompute;
        m.sampler(0, S::TexTarget::k2D);
        const uint32_t t = m.temp();
        m.emit(Op::kTex, S::rdst(t), S::msrc(m.imm_f(0, 0, 0, 0)));
        expect("texture", m, "not supported");
    }
    {
        Module m;
        m.stage = Stage::kCompute;
        const uint32_t t = m.temp(2);
        m.emit(Op::kF2D, S::rdst(t, 0x3), S::msrc(m.imm_f(1, 0, 0, 0)));
        m.emit(Op::kDAdd, S::rdst(t + 1, 0x3), S::rsrc(t), S::rsrc(t));
        expect("double", m, "doubles");
    }
    {
        Module m;
        m.stage = Stage::kCompute;
        m.sbuf(0, true);
        const uint32_t t = m.temp();
        S::Inst& in = m.emit(Op::kAtomG, S::rdst(t, 1), S::msrc(m.imm_u(0, 0, 0, 0)), S::msrc(m.imm_u(1, 0, 0, 0)), S::msrc(m.imm_u(2, 0, 0, 0)));
        in.unit = 0;
        expect("atomic", m, "not supported");
    }
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t seed = argc > 1 ? static_cast<uint32_t>(std::strtoul(argv[1], nullptr, 0)) : 1;
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    rejects();
    for (const Case& c : corpus()) run_case(c, seed);
    std::printf("ir3_cg_test: %llu checks, %d failures; %llu shaders x 2 generations, %llu invocations, %llu emulated instructions "
                "(%llu divergent), up to %u parked points\n",
                static_cast<unsigned long long>(checks), fails, static_cast<unsigned long long>(shaders), static_cast<unsigned long long>(invocations),
                static_cast<unsigned long long>(emu_instrs), static_cast<unsigned long long>(divergent), max_parked);
    return fails ? 1 : 0;
}
