// Host test of the Gen8 to Gen11 3D and compute command emission: batches decoded by their headers, checked against the PRMs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-gen8/render_cmd.h"
#include "drivers/intel-xe/eu/gen.h"

#include <stdio.h>
#include <stdlib.h>

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
}

// What the engine, the memory and the shader cache would do: never reached by the batches built here
namespace fb::gen8 {
bool engine_start(Device&, Engine&) { return false; }
bool engine_idle(Engine&) { return true; }
bool engine_poll(Engine&, uint32_t) { return true; }
bool engine_wait(Engine&, uint32_t) { return true; }
uint32_t seqno_done(const Engine&) { return 0; }
bool ring_begin(Engine&, uint32_t) { return false; }
void ring_emit(Engine&, uint32_t) {}
bool request_end(Engine&) { return false; }
bool request_batch(Engine&, uint64_t) { return false; }
bool sysmem_alloc(Device&, Mem&, uint64_t) { return false; }
void sysmem_free(Device&, Mem&) {}
Mem driver_alloc(Device&, uint64_t, bool) { return Mem{}; }
bool shaders_trim(Device&, size_t) { return false; }
bool gather_surface(HwSurf&) { return false; }
uint32_t stat_register(uint32_t kind) { return 0x2310 + 8 * (kind - kCountStats); }
bool Device::wake() const { return true; }
} // namespace fb::gen8

// The shader compiler of render.cc, which only the Batch functions are linked for
namespace fb::xe::eu {
const Gen* gen_for_ip(uint32_t) { return nullptr; }
bool compile(const gpu::shader::Module&, const CgOptions&, Program&, const char** err) { return *err = "host test", false; }
}
namespace gpu::shader {
bool lower_gather_lodq(const Module&, const uint8_t*, uint16_t, Module&, const uint8_t*) { return false; }
}

namespace {

using namespace fb::gen8;
namespace P = gpu::pipe;

int checks, failures;
uint32_t gen;

void check_eq(unsigned long long a, unsigned long long b, const char* what, int line) {
    ++checks;
    if (a != b) ++failures, printf("state_test.cc:%d: G=%u: %s = 0x%llx, expected 0x%llx\n", line, gen, what, a, b);
}
#define CHECK_EQ(a, b) check_eq((a), (b), #a, __LINE__)
#define CHECK(c) check_eq(!!(c), 1, #c, __LINE__)

// Opcodes (header bits 31:16, BDW vol 2b)
enum : uint32_t {
    kSba = 0x6101, kSelect = 0x6904, kPipeControl = 0x7a00, kPrimitive = 0x7b00, kVs = 0x7810, kPs = 0x7820,
    kUrbVs = 0x7830, kUrbHs = 0x7831, kUrbDs = 0x7832, kUrbGs = 0x7833, kAllocVs = 0x7912, kAllocPs = 0x7916,
    kConstVs = 0x7815, kConstPs = 0x7817, kBtPs = 0x782a, kDepth = 0x7805, kStencil = 0x7806, kHier = 0x7807,
    kClear = 0x7804, kRect = 0x7900, kPattern = 0x791c, kHzOp = 0x7852, kVertexElements = 0x7809, kVertexBuffers = 0x7808,
    kSbe = 0x781f, kPsExtra = 0x784f, kMultisample = 0x780d, kVfe = 0x7000, kIdLoad = 0x7002, kWalker = 0x7105,
    kMediaFlush = 0x7004, kVfStatistics = 0x680b,
};

struct Cmd {
    uint32_t op, at, len; // opcode, cmd dword index, dwords
};

// Splits the commands by their length fields: MI (type 0) 7:0 or 9:0 for MI_STORE_DATA_IMM, single dwords below 10h;
// PIPELINE_SELECT and 3DSTATE_VF_STATISTICS are single dwords too
struct Decoded {
    gpu::Vec<Cmd> c;
    bool ok = true;
    explicit Decoded(const Batch& b) {
        for (uint32_t i = 0; i < b.cmd.size();) {
            const uint32_t h = b.cmd[i], type = h >> 29;
            uint32_t len = 0, op = h >> 16;
            if (type == 3) len = op == kSelect || op == kVfStatistics ? 1 : (h & 0xff) + 2; // two without a length field
            else if (type == 0) {
                const uint32_t mi = h >> 23 & 0x3f;
                op = 0x1000 | mi; // MI commands by their opcode alone
                len = mi < 0x10 ? 1 : mi == 0x20 ? (h & 0x3ff) + 2 : (h & 0xff) + 2;
            } else {
                ok = false;
                return;
            }
            if (!c.push(Cmd{op, i, len})) ok = false;
            i += len;
            if (i > b.cmd.size()) ok = false;
        }
    }
    int find(uint32_t op, uint32_t from = 0) const {
        for (uint32_t i = from; i < c.size(); ++i)
            if (c[i].op == op) return static_cast<int>(i);
        return -1;
    }
    uint32_t count(uint32_t op) const {
        uint32_t n = 0;
        for (const Cmd& x : c) n += x.op == op;
        return n;
    }
};

bool reloc_at(const Batch& b, uint32_t dw) {
    for (uint32_t r : b.relocs)
        if (r == dw) return true;
    return false;
}

struct Gpu {
    Device d;
    Render r;
    Gpu(Platform p, uint16_t id) {
        d.info_hw = &platform_info(p), d.chip.platform = p, d.chip.device = id, d.r3d = &r;
        if (p == Platform::kSkl) d.topo.slice_mask = 1, d.topo.subslice_mask = 0x7, d.topo.subslices = 3, d.topo.eus = 24;
        if (p == Platform::kIcl) d.topo.slice_mask = 1, d.topo.subslice_mask = 0xff, d.topo.subslices = 8, d.topo.eus = 64;
        d.topo.known = p != Platform::kBdw;
    }
};

constexpr uint64_t kVsKsp = 0x10000, kFsKsp = 0x20000, kFs16 = 0x80, kVb = 0x300000, kRt = 0x400000;
constexpr uint64_t kZ = 0x500000, kHiz = 0x600000, kCsKsp = 0x30000;

void fill_shaders(HwShader& vs, HwShader& fs) {
    vs.ksp = kVsKsp, vs.prog.stage = gpu::shader::Stage::kVertex;
    (void)vs.prog.vs_attrs.push(eu::VsAttr{});
    vs.prog.vue_slots = 2, vs.prog.urb_read_regs = 1, vs.prog.grf_start = 1, vs.prog.grfs = 8;
    fs.ksp = kFsKsp, fs.prog.stage = gpu::shader::Stage::kFragment;
    fs.prog.simd16 = kFs16, fs.prog.grf_start = 2, fs.prog.grf_start16 = 3, fs.prog.color_mask = 1, fs.prog.grfs = 16;
}

void fill_draw(DrawSetup& s, const HwShader& vs, const HwShader& fs, bool depth) {
    s.vs = &vs, s.fs = &fs;
    s.fb_width = 64, s.fb_height = 32;
    s.view[0].vp.w = 64, s.view[0].vp.h = 32;
    s.nrt = 1;
    HwSurf& rt = s.rt[0];
    rt.addr = kRt, rt.format = 0xc7, rt.type = 1, rt.width = 64, rt.height = 32, rt.pitch = 256, rt.tiled_y = true; // R8G8B8A8_UNORM
    s.vb[0].addr = kVb, s.vb[0].size = 48, s.vb[0].stride = 16;
    s.elem_valid[0] = true, s.elem[0].format = 0, s.elem[0].bytes = 16; // R32G32B32A32_FLOAT
    s.draw.count = 3;
    if (depth) {
        s.has_depth = true;
        HwSurf& z = s.depth;
        z.addr = kZ, z.format = 1, z.type = 1, z.width = 64, z.height = 32, z.pitch = 256, z.tiled_y = true; // D32_FLOAT
        z.hiz.addr = kHiz, z.hiz.pitch = 128, z.hiz.clear = 1.0f;
        s.ds.depth_test = true, s.ds.depth_write = true;
    }
}

template <uint32_t G> void test_draw() {
    gen = G;
    Gpu g(G == 80 ? Platform::kBdw : G == 90 ? Platform::kSkl : Platform::kIcl, G == 80 ? 0x1616 : G == 90 ? 0x1916 : 0x8a52);
    HwShader vs, fs;
    fill_shaders(vs, fs);
    DrawSetup s;
    fill_draw(s, vs, fs, true);
    Batch b;
    const UrbRows rows{2, 0, 0, 0};
    CHECK(emit_draw(g.d, b, s, false, rows));
    CHECK(!b.oom);
    const Decoded x(b);
    CHECK(x.ok);
    if (getenv("STATE_DUMP"))
        for (const Cmd& c : x.c) printf("G=%u %4u: %04x len %u\n", G, c.at, c.op, c.len);
    uint32_t total = 0;
    for (const Cmd& c : x.c) total += c.len;
    CHECK_EQ(total, b.cmd.size());

    // STATE_BASE_ADDRESS: 16 / 19 / 22 dwords, General and Surface State addresses relocated, all with modify bits
    const int sba = x.find(kSba);
    CHECK(sba >= 0);
    if (sba < 0) return;
    const uint32_t* p = &b.cmd[x.c[sba].at];
    CHECK_EQ(x.c[sba].len, G >= 110 ? 22u : G >= 90 ? 19u : 16u);
    CHECK_EQ(p[1] & 1, 1), CHECK_EQ(p[4] & 1, 1), CHECK_EQ(p[6] & 1, 1);
    CHECK(reloc_at(b, x.c[sba].at + 4)), CHECK(reloc_at(b, x.c[sba].at + 6));
    CHECK_EQ(p[4] >> 4 & 0x7f, (G >= 90 ? 2u : 0x18u)); // MOCS of surface state
    // a stalling flush with its post-sync write before it (BDW vol 2b STATE_BASE_ADDRESS)
    CHECK(sba > 0 && x.c[sba - 1].op == kPipeControl);
    if (sba > 0) CHECK_EQ(b.cmd[x.c[sba - 1].at + 1] >> 20 & 1, 1);

    // URB: VS from the start of the URB space after the push constants, entries of one slice, a multiple of 8
    const int urb = x.find(kUrbVs);
    CHECK(urb > sba);
    if (urb >= 0) {
        const uint32_t u = b.cmd[x.c[urb].at + 1];
        const uint32_t entries = u & 0xffff, limit = G == 80 ? 2560 : G == 90 ? 1856 : 2384;
        CHECK_EQ(u >> 16 & 0x1ff, rows.vs - 1);
        CHECK(entries >= 64 && entries <= limit && entries % 8 == 0);
        CHECK(u >> 25 >= 4); // in 8 KB units, after 32 KB of push constants
        CHECK_EQ(x.c[urb + 1].op, kUrbHs), CHECK_EQ(x.c[urb + 2].op, kUrbDs), CHECK_EQ(x.c[urb + 3].op, kUrbGs);
    }
    // push constant allocations before constants, a CS stall after each on ICL
    const int alloc = x.find(kAllocVs);
    CHECK(alloc > sba && alloc < x.find(kConstVs));
    if (alloc >= 0 && G >= 110) CHECK_EQ(x.c[alloc + 1].op, kPipeControl);
    if (alloc >= 0) CHECK_EQ(b.cmd[x.c[alloc].at + 1], 8u); // offset 0 KB, 8 KB
    // ICL: 32 PIPE_CONTROLs after SAMPLE_PATTERN
    const int pat = x.find(kPattern);
    CHECK(pat > sba);
    if (pat >= 0 && G >= 110)
        for (int i = 1; i <= 32; ++i) CHECK_EQ(x.c[pat + i].op, kPipeControl);

    // 3DSTATE_VS: kernel and threads (U10-1: BDW 503, SKL 335, ICL 363)
    const int vsc = x.find(kVs);
    CHECK(vsc > urb);
    if (vsc >= 0) {
        const uint32_t* v = &b.cmd[x.c[vsc].at];
        CHECK_EQ(x.c[vsc].len, 9u);
        CHECK_EQ(v[1] | uint64_t{v[2]} << 32, kVsKsp);
        CHECK_EQ(v[7] >> (G >= 110 ? 22 : 23), G == 80 ? 503u : G == 90 ? 335u : 363u); // ICL 31:22
        CHECK_EQ(v[7] & 1, 1); // enable
    }
    // 3DSTATE_PS: SIMD8 at KSP0 and SIMD16 at KSP2, threads per PSD, GRF starts
    const int ps = x.find(kPs);
    CHECK(ps > x.find(kBtPs));
    if (ps >= 0) {
        const uint32_t* v = &b.cmd[x.c[ps].at];
        CHECK_EQ(x.c[ps].len, 12u);
        CHECK_EQ(v[1] | uint64_t{v[2]} << 32, kFsKsp);
        CHECK_EQ(v[10] | uint64_t{v[11]} << 32, kFsKsp + kFs16);
        CHECK_EQ(v[6] & 7, 3);
        CHECK_EQ(v[6] >> 23, G == 80 ? 61u : 63u);
        CHECK_EQ(v[7] >> 16 & 0x7f, 2), CHECK_EQ(v[7] & 0x7f, 3);
    }
    const int extra = x.find(kPsExtra);
    CHECK(extra >= 0);
    if (extra >= 0 && G < 110) CHECK_EQ(b.cmd[x.c[extra].at + 1] >> 31, 1); // Pixel Shader Valid, not in the ICL text
    CHECK_EQ(x.c[x.find(kSbe)].len, G >= 90 ? 6u : 4u);

    // depth: 2D D32_FLOAT, writes on, HiZ with valid clear value, then HIER, STENCIL, CLEAR_PARAMS in that order
    const int z = x.find(kDepth);
    CHECK(z > sba);
    if (z >= 0) {
        const uint32_t* v = &b.cmd[x.c[z].at];
        CHECK_EQ(x.c[z].len, 8u);
        CHECK_EQ(v[1] >> 29, 1), CHECK_EQ(v[1] >> 28 & 1, 1), CHECK_EQ(v[1] >> 22 & 1, 1);
        CHECK_EQ(v[1] >> 18 & 7, 1), CHECK_EQ(v[1] & 0x3ffff, 255);
        CHECK_EQ(v[2] | uint64_t{v[3]} << 32, kZ);
        CHECK_EQ(v[4] >> 18, 31), CHECK_EQ(v[4] >> 4 & 0x3fff, 63);
        CHECK_EQ(x.c[z + 1].op, kHier), CHECK_EQ(x.c[z + 2].op, kStencil), CHECK_EQ(x.c[z + 3].op, kClear);
        const uint32_t* h = &b.cmd[x.c[z + 1].at];
        CHECK_EQ(h[1] & 0x1ffff, 127), CHECK_EQ(h[2] | uint64_t{h[3]} << 32, kHiz);
        CHECK_EQ(b.cmd[x.c[z + 2].at + 1] >> 31, 0);
        const uint32_t* c = &b.cmd[x.c[z + 3].at];
        CHECK_EQ(c[1], 0x3f800000), CHECK_EQ(c[2] & 1, 1);
    }
    // vertex buffer at its address, one element, then the draw last before the counts
    const int vb = x.find(kVertexBuffers);
    CHECK(vb >= 0);
    if (vb >= 0) CHECK_EQ(b.cmd[x.c[vb].at + 2] | uint64_t{b.cmd[x.c[vb].at + 3]} << 32, kVb);
    const int prim = x.find(kPrimitive);
    CHECK(prim > z && prim > ps && prim > vb && prim > x.find(kRect));
    if (prim >= 0) CHECK_EQ(b.cmd[x.c[prim].at + 2], 3u);
    CHECK_EQ(x.count(kSelect), 0u);

    // the next draw of the batch: neither base addresses nor URB nor depth buffers again
    Batch b2;
    CHECK(emit_draw(g.d, b2, s, true, rows));
    const Decoded y(b2);
    CHECK(y.ok);
    CHECK_EQ(y.count(kSba), 0u), CHECK_EQ(y.count(kUrbVs), 0u), CHECK_EQ(y.count(kDepth), 0u), CHECK_EQ(y.count(kPrimitive), 1u);

    // push constants without inputs: no MOCS for constants on BDW (vol 2b 3DSTATE_CONSTANT_*), the SBE attribute count
    // and PS_EXTRA Attribute Enable agree (vol 2b bit 8)
    HwShader pvs, pfs;
    fill_shaders(pvs, pfs);
    pvs.prog.push_regs = pfs.prog.push_regs = 1;
    DrawSetup pu;
    fill_draw(pu, pvs, pfs, false);
    Batch b4;
    CHECK(emit_draw(g.d, b4, pu, false, rows));
    const Decoded q(b4);
    const int cv = q.find(kConstVs), sbe = q.find(kSbe), pe = q.find(kPsExtra);
    CHECK(cv >= 0 && sbe >= 0 && pe >= 0);
    if (cv >= 0) CHECK_EQ(b4.cmd[q.c[cv].at] >> 8 & 0x7f, G == 80 ? 0u : uint32_t{kMocs<G>});
    if (sbe >= 0 && pe >= 0) CHECK_EQ(b4.cmd[q.c[sbe].at + 1] >> 22 & 0x3f ? 1u : 0u, b4.cmd[q.c[pe].at + 1] >> 8 & 1);

    // stencil without depth: a 2D depth buffer of its size at address 0, depth writes off
    DrawSetup t;
    fill_draw(t, vs, fs, false);
    t.has_stencil = true;
    HwSurf& st = t.stencil;
    st.addr = 0x700000, st.format = 0, st.width = 64, st.height = 32, st.pitch = 128, st.w_tiled = true;
    Batch b3;
    CHECK(emit_draw(g.d, b3, t, false, rows));
    const Decoded w(b3);
    const int z3 = w.find(kDepth);
    CHECK(z3 >= 0);
    if (z3 >= 0) {
        const uint32_t* v = &b3.cmd[w.c[z3].at];
        CHECK_EQ(v[1] >> 29, 1), CHECK_EQ(v[1] >> 28 & 1, 0), CHECK_EQ(v[1] >> 27 & 1, 1), CHECK_EQ(v[2] | v[3], 0);
        CHECK_EQ(v[4] >> 18, 31), CHECK_EQ(v[4] >> 4 & 0x3fff, 63);
        const uint32_t* sb = &b3.cmd[w.c[z3 + 2].at];
        CHECK_EQ(sb[1] >> 31, 1), CHECK_EQ(sb[1] & 0x1ffff, 127), CHECK_EQ(sb[2] | uint64_t{sb[3]} << 32, 0x700000);
    }
}

// HiZ clear: the operation, a post-sync PIPE_CONTROL, the empty operation (BDW vol 7 Depth Buffer Clear)
template <uint32_t G> void test_hiz() {
    gen = G;
    Gpu g(G == 80 ? Platform::kBdw : G == 90 ? Platform::kSkl : Platform::kIcl, G == 80 ? 0x1616 : G == 90 ? 0x1916 : 0x8a52);
    HwSurf z;
    z.addr = kZ, z.format = 1, z.width = 60, z.height = 30, z.pitch = 256, z.tiled_y = true;
    z.hiz.addr = kHiz, z.hiz.pitch = 128;
    Batch b;
    CHECK(emit_hiz(g.d, b, z, HizOp::kClear, nullptr, 0, true));
    const Decoded x(b);
    CHECK(x.ok);
    const int op = x.find(kHzOp, static_cast<uint32_t>(x.find(kDepth)));
    CHECK(op > x.find(kDepth) && op > x.find(kRect) && x.find(kRect) > x.find(kDepth));
    if (op < 0) return;
    const uint32_t* v = &b.cmd[x.c[op].at];
    CHECK_EQ(v[1] >> 30 & 1, 1);                 // depth clear
    CHECK_EQ(v[3], (32u << 16) | 64u);           // max exclusive, 8 x 4 aligned
    CHECK_EQ(x.c[op + 1].op, kPipeControl);
    CHECK_EQ(b.cmd[x.c[op + 1].at + 1] >> 14 & 3, 1); // write immediate
    CHECK_EQ(x.c[op + 2].op, kHzOp), CHECK_EQ(b.cmd[x.c[op + 2].at + 1], 0u);
}

// One workgroup of 8 invocations: GPGPU selected and back to 3D, VFE before the descriptor, then the walker
template <uint32_t G> void test_compute() {
    gen = G;
    Gpu g(G == 80 ? Platform::kBdw : G == 90 ? Platform::kSkl : Platform::kIcl, G == 80 ? 0x1616 : G == 90 ? 0x1916 : 0x8a52);
    HwShader cs;
    cs.ksp = kCsKsp, cs.prog.stage = gpu::shader::Stage::kCompute, cs.prog.simd = 8, cs.prog.local_ids = 1;
    ComputeSetup s;
    s.cs = &cs, s.groups[0] = s.groups[1] = s.groups[2] = 1, s.local_size[0] = 8;
    Batch b;
    CHECK(emit_compute(g.d, b, s));
    const Decoded x(b);
    CHECK(x.ok);
    const int sel = x.find(kSelect), vfe = x.find(kVfe), id = x.find(kIdLoad), walk = x.find(kWalker);
    CHECK(x.find(kSba) < sel && sel < vfe && vfe < id && id < walk && walk >= 0);
    if (sel >= 0) CHECK_EQ(b.cmd[x.c[sel].at] & 0x3, 2);
    if (vfe >= 0) CHECK_EQ(b.cmd[x.c[vfe].at + 3] >> 16, G == 80 ? 23u * 7 - 1 : G == 90 ? 24u * 7 - 1 : 64u * 8 - 1);
    const int back = x.find(kSelect, static_cast<uint32_t>(sel + 1));
    CHECK(back > walk);
    if (back >= 0) CHECK_EQ(b.cmd[x.c[back].at] & 0x3, 0);
    CHECK_EQ(x.c[walk + 1].op, kMediaFlush);

    // shared memory without a barrier: BDW allocates one anyway (vol 2d INTERFACE_DESCRIPTOR_DATA)
    s.shared_bytes = 4096;
    Batch b2;
    CHECK(emit_compute(g.d, b2, s));
    const Decoded y(b2);
    const int id2 = y.find(kIdLoad);
    CHECK(id2 >= 0);
    if (id2 < 0) return;
    const uint32_t at = b2.cmd[y.c[id2].at + 3] / 4;
    CHECK(at + 6 < b2.state.size());
    if (at + 6 >= b2.state.size()) return;
    const uint32_t dw6 = b2.state[at + 6];
    CHECK_EQ(dw6 >> 21 & 1, G == 80 ? 1u : 0u);
    CHECK_EQ(dw6 >> 16 & 0x1f, G == 80 ? 1u : 3u);
}

} // namespace

int main() {
    test_draw<80>(), test_draw<90>(), test_draw<110>();
    test_hiz<80>(), test_hiz<90>(), test_hiz<110>();
    test_compute<80>(), test_compute<90>(), test_compute<110>();
    printf("state: %s, %d checks, %d errors\n", failures ? "FAILED" : "ok", checks, failures);
    return failures != 0;
}
