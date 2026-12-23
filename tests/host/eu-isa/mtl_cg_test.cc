// Xe-LPG (Meteor Lake) code generation: whole programs decoded and validated by Mesa 27's gen library; scratch arrays and
// spills as LSC messages through the scratch surface state at g0.5 (a0 extended descriptors)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "gen.h" // Mesa
#include "util/ralloc.h"
#include "dev/intel_device_info.h"
#undef GFX_VER

#include "drivers/intel-xe/eu/cg.h"
#include "drivers/intel-xe/eu/gen.h"
#include "core/shader/ir.h"

namespace eu = fb::xe::eu;
namespace ir = gpu::shader;
using ir::Module;
using ir::Op;
using ir::Sem;
using ir::Stage;

static int checks, fails;
#define CHECK(c) (++checks, (c) ? void() : (++fails, void(printf("  FAIL line %d: %s\n", __LINE__, #c))))

static size_t count(const std::string& h, const char* n) {
    size_t c = 0;
    for (size_t at = h.find(n); at != std::string::npos; at = h.find(n, at + 1)) ++c;
    return c;
}

// A temp array written and read with relative indices (vp_arrays of tests/host/xe-cg-test/gens.inc, as a fragment shader)
static Module fs_arrays(uint32_t len) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), idx = m.input(Sem::kGeneric, 1, ir::Interp::kFlat);
    const uint32_t o = m.output(Sem::kColor);
    const uint32_t arr = m.temp(len), t = m.temp(2);
    m.array(arr, len);
    for (uint32_t k = 0; k < len; ++k)
        m.emit(Op::kMul, ir::rdst(arr + k), ir::isrc(a), ir::msrc(m.imm_f(float(k), float(k) + 0.5f, -float(k), 1)));
    m.emit(Op::kAnd, ir::rdst(t), ir::isrc(idx), ir::msrc(m.imm_u(len - 1, len - 1, 0xffff, 3)));
    ir::Dst d = ir::rdst(arr + 1, 0x5);
    d.rel = t, d.rel_comp = 3;
    m.emit(Op::kAdd, d, ir::isrc(a), ir::msrc(m.imm_f(100, 100, 100, 100)));
    ir::Src s = ir::rsrc(arr);
    s.rel = t, s.rel_comp = 0;
    m.emit(Op::kAdd, ir::odst(o), s, ir::rsrc(arr + 3));
    return m;
}

// Many values live at once: spills with few registers
static Module vs_pressure(uint32_t n) {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    const uint32_t o = m.output(Sem::kPosition);
    const uint32_t t = m.temp(n + 1);
    for (uint32_t k = 0; k < n; ++k)
        m.emit(Op::kMad, ir::rdst(t + k), ir::isrc(a), ir::msrc(m.imm_f(float(k) + 1, 2, 3, 4)), ir::isrc(b));
    m.emit(Op::kMov, ir::rdst(t + n), ir::rsrc(t));
    for (uint32_t k = 1; k < n; ++k) m.emit(Op::kMul, ir::rdst(t + n), ir::rsrc(t + n), ir::rsrc(t + k));
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t + n));
    return m;
}

// Compiles for the device, then decodes, validates and prints the program with Mesa; returns the printed text
static std::string build(const intel_device_info& dev, const eu::Gen& g, const Module& m, eu::CgOptions o, eu::Program& p) {
    o.gen = &g;
    const char* err = nullptr;
    if (!eu::compile(m, o, p, &err)) {
        printf("  compile: %s\n", err ? err : "?");
        CHECK(false);
        return "";
    }
    void* mem = ralloc_context(nullptr);
    gen_decode_params d{};
    d.devinfo = &dev, d.raw_bytes = p.code.data(), d.raw_bytes_size = int(p.code.size() * 4), d.mem_ctx = mem;
    const bool decoded = gen_decode(&d);
    CHECK(decoded && !d.num_errors);
    gen_validate_params v{};
    v.devinfo = &dev, v.insts = d.insts, v.num_insts = d.num_insts, v.mem_ctx = mem;
    if (decoded) gen_validate(&v);
    // gen_decode() leaves the destination stride of SYNC, which has no destination, at 0: not an error of the encoding
    int errors = 0;
    for (int i = 0; i < v.num_errors; ++i) {
        const gen_inst& in = d.insts[v.errors[i].index];
        if (in.opcode == GEN_OP_SYNC && !strcmp(v.errors[i].msg, "Destination horizontal stride must not be 0.")) continue;
        if (++errors > 4) continue;
        printf("  mesa: inst %u: %s\n   ", v.errors[i].index, v.errors[i].msg);
        gen_print_inst(&dev, stdout, &in, GEN_PRINT_NONE);
    }
    CHECK(decoded && !errors);
    char* text = nullptr;
    size_t len = 0;
    FILE* fp = open_memstream(&text, &len);
    gen_print_params pp{};
    pp.devinfo = &dev, pp.fp = fp, pp.flags = gen_print_flags(GEN_PRINT_TRANSLATED_SENDS | GEN_PRINT_IGNORE_ENV);
    pp.insts = d.insts, pp.num_insts = d.num_insts;
    if (decoded) gen_print(&pp);
    fclose(fp);
    std::string r = text ? text : "";
    free(text);
    ralloc_free(mem);
    if (getenv("MTL_CG_DUMP")) printf("%s\n", r.c_str());
    return r;
}

int main() {
    struct { int devid; uint32_t ip; } const devs[] = {{0x7d45, 1270}, {0x7d51, 1274}};
    for (const auto& dv : devs) {
        intel_device_info dev{};
        if (!intel_get_device_info_from_pci_id(dv.devid, &dev) || dev.verx10 != 125) return 1;
        const eu::Gen& g = *eu::gen_for_ip(dv.ip);
        printf("== %s (0x%04x)\n", g.name, dv.devid);
        CHECK(g.scratch_lsc && !g.scratch_surface);

        // scratch arrays (isel.cc): per-lane loads and stores through the a0 descriptors, no stateless header
        for (const uint32_t len : {8u, 32u}) {
            eu::CgOptions o;
            o.max_array_regs = 0;
            eu::Program p;
            const std::string t = build(dev, g, fs_arrays(len), o, p);
            CHECK(p.scratch > 0);
            // a0 bytes 16 (reads), 20 / 24 (writes of one / two registers); Mesa names send descriptors by words
            CHECK(count(t, "load.ugm.d32.a32.ss[a0.8]") > 0);
            CHECK(count(t, "store.ugm.d32.a32.ss[a0.10]") + count(t, "store.ugm.d32.a32.ss[a0.12]") > 0);
            CHECK(count(t, "hdc") == 0 && count(t, "253") == 0);
        }
        // spills (spill.cc): byte offsets of 16 lanes, then LSC loads and stores of up to two registers
        for (const uint32_t grfs : {4u, 6u}) {
            eu::CgOptions o;
            o.max_grfs = grfs;
            eu::Program p;
            const std::string t = build(dev, g, vs_pressure(24), o, p);
            CHECK(p.spilled > 0);
            CHECK(count(t, "load.ugm.d32.a32.ss[a0.8]") > 0 && count(t, "store.ugm.d32.a32.ss[a0.1") > 0);
            CHECK(count(t, "hdc") == 0 && count(t, "253") == 0);
        }
    }
    printf("mtl_cg_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
