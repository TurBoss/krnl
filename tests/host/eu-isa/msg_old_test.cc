// Legacy message descriptors (Gfx7 to Gfx12) against Mesa 21.3.9 brw_eu.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <map>
#include <string>
extern "C" {
#include "brwcheck.h"
}
#include "brw_eu.h"
#include "drivers/intel-xe/eu/msg.h"
namespace eu = fb::xe::eu;

static int checks, fails;
static void check(const eu::Gen& g, const char* name, const eu::Msg& m, unsigned sfid, uint32_t desc, uint32_t ex = 0) {
    static std::map<std::string, int> seen;
    ++checks;
    if (!m.err && m.sfid == sfid && m.desc == desc && m.ex_desc == ex) return;
    ++fails;
    if (++seen[std::string(g.name) + name] > 2) return;
    printf("FAIL %s %s: ours %u %08x %08x (%s) ref %u %08x %08x\n", g.name, name, m.sfid, m.desc, m.ex_desc,
           m.err ? m.err : "-", sfid, desc, ex);
}
static void absent(const eu::Gen& g, const char* name, const eu::Msg& m) {
    ++checks;
    if (!m.err) printf("FAIL %s %s: accepted\n", g.name, name), ++fails;
}

int main() {
    struct { unsigned dev, ver; } const devs[] = {{0x0162, 70}, {0x0412, 75}, {0x1616, 80}, {0x1912, 90}, {0x8a52, 110}, {0x4905, 120}};
    const unsigned DC1 = HSW_SFID_DATAPORT_DATA_CACHE_1, DC0 = GFX7_SFID_DATAPORT_DATA_CACHE,
                   RC = GFX6_SFID_DATAPORT_RENDER_CACHE;
    for (const auto& dv : devs) {
        if (brwcheck_init(dv.dev)) return printf("device %x unknown\n", dv.dev), 1;
        const intel_device_info* d = (const intel_device_info*)brwcheck_devinfo();
        const eu::Gen& g = *eu::gen_for(dv.ver);
        const int before = checks;
        const unsigned UNT = dv.ver == 70 ? DC0 : DC1, TYP = dv.ver == 70 ? RC : DC1; // Gfx7: data cache 0, render cache
        for (unsigned b : {0u, 1u, 37u, 253u, 254u, 255u})
            for (unsigned simd : {8u, 16u}) {
                for (unsigned n = 1; n <= 4; ++n)
                    for (int w = 0; w < 2; ++w) {
                        check(g, "untyped", eu::hdc_untyped(w, b, n, simd, g), UNT, b | brw_dp_untyped_surface_rw_desc(d, simd, n, w));
                        if (simd == 8)
                            for (unsigned grp : {0u, 8u, 16u, 24u})
                                check(g, "typed", eu::hdc_typed(w, b, n, grp, g), TYP, b | brw_dp_typed_surface_rw_desc(d, 8, grp, n, w));
                        if (dv.ver >= 80) check(g, "a64 untyped", eu::a64_untyped(w, n, simd, g), DC1, brw_dp_a64_untyped_surface_rw_desc(d, simd, n, w));
                        else absent(g, "a64 untyped", eu::a64_untyped(w, n, simd, g));
                    }
                for (int ret = 0; ret < 2; ++ret) {
                    for (unsigned op = 1; op < 16; ++op) {
                        check(g, "untyped atomic", eu::hdc_untyped_atomic(eu::Atomic(op), b, simd, ret, g), UNT, b | brw_dp_untyped_atomic_desc(d, simd, op, ret));
                        for (unsigned grp : {0u, 8u})
                            check(g, "typed atomic", eu::hdc_typed_atomic(eu::Atomic(op), b, grp, ret, g), TYP, b | brw_dp_typed_atomic_desc(d, 8, grp, op, ret));
                        for (unsigned bits : {16u, 32u, 64u})
                            if (dv.ver >= (bits == 16 ? 120u : 80u))
                                check(g, "a64 atomic", eu::a64_atomic(eu::Atomic(op), bits, ret, g), DC1, brw_dp_a64_untyped_atomic_desc(d, 8, bits, op, ret));
                            else absent(g, "a64 atomic", eu::a64_atomic(eu::Atomic(op), bits, ret, g));
                    }
                    for (unsigned op = 1; op < 4; ++op) {
                        if (dv.ver >= 90) {
                            check(g, "float atomic", eu::hdc_untyped_atomic(eu::FloatAtomic(op), b, simd, ret, g), DC1, b | brw_dp_untyped_atomic_float_desc(d, simd, op, ret));
                            for (unsigned bits : {16u, 32u})
                                if (bits == 32 || dv.ver >= 120)
                                    check(g, "a64 float atomic", eu::a64_atomic(eu::FloatAtomic(op), bits, ret, g), DC1, brw_dp_a64_untyped_atomic_float_desc(d, 8, bits, op, ret));
                        } else {
                            absent(g, "float atomic", eu::hdc_untyped_atomic(eu::FloatAtomic(op), b, simd, ret, g));
                        }
                    }
                }
                for (int w = 0; w < 2; ++w) {
                    for (unsigned bits : {8u, 16u, 32u}) {
                        const unsigned size = bits == 8 ? 0 : bits == 16 ? 1 : 2; // Mesa asserts Gfx7.5: IVB vol. 4 part 1 p.248
                        const unsigned byte_ref = dv.ver == 70 ? (w ? 12u : 4u) << 14 | ((simd == 16 ? 1u : 0u) | size << 2) << 8
                                                               : brw_dp_byte_scattered_rw_desc(d, simd, bits, w);
                        check(g, "byte scattered", eu::hdc_byte_scattered(w, b, bits, simd, g), DC0, b | byte_ref);
                        if (dv.ver >= 90 || (dv.ver == 80 && w)) check(g, "a64 byte scattered", eu::a64_byte_scattered(w, bits, simd, g), DC1, brw_dp_a64_byte_scattered_rw_desc(d, simd, bits, w));
                    }
                    // Mesa uses the Gfx6 type numbers for writes, which are the same from Gfx7 on
                    check(g, "dword scattered", eu::hdc_dword_scattered(w, b, simd, g), DC0, b | brw_dp_dword_scattered_rw_desc(d, simd, w));
                }
            }
        for (unsigned ow : {1u, 2u, 4u, 8u})
            for (int w = 0; w < 2; ++w)
                for (int al = w; al < 2; ++al) {
                    check(g, "oword block", eu::hdc_oword_block(w, 9, ow, al, g), DC0, 9 | brw_dp_oword_block_rw_desc(d, al, ow * 4, w));
                    if (dv.ver >= 90) check(g, "a64 oword block", eu::a64_oword_block(w, ow, al, g), DC1, brw_dp_a64_oword_block_rw_desc(d, al, ow * 4, w));
                }
        // render target
        for (unsigned rt = 0; rt < 8; ++rt)
            for (int last = 0; last < 2; ++last)
                for (int mode = 0; mode < 5; ++mode)
                    for (int coarse = 0; coarse < (dv.ver >= 110 ? 2 : 1); ++coarse) {
                        eu::RtMsg m;
                        const unsigned ctl[] = {BRW_DATAPORT_RENDER_TARGET_WRITE_SIMD8_SINGLE_SOURCE_SUBSPAN01,
                                                BRW_DATAPORT_RENDER_TARGET_WRITE_SIMD16_SINGLE_SOURCE,
                                                BRW_DATAPORT_RENDER_TARGET_WRITE_SIMD8_DUAL_SOURCE_SUBSPAN01,
                                                BRW_DATAPORT_RENDER_TARGET_WRITE_SIMD8_DUAL_SOURCE_SUBSPAN23,
                                                BRW_DATAPORT_RENDER_TARGET_WRITE_SIMD16_SINGLE_SOURCE_REPLICATED};
                        m.bti = rt + 3, m.last = last, m.coarse = coarse, m.simd = mode == 1 || mode == 4 ? 16 : 8;
                        m.dual_source = mode == 2 || mode == 3, m.group = mode == 3 ? 8 : 0, m.replicated = mode == 4;
                        if (dv.ver >= 110) m.index = rt;
                        check(g, "rt write", eu::rt_write(m, g), RC, brw_fb_write_desc(d, rt + 3, ctl[mode], last, coarse), dv.ver >= 110 ? rt << 12 : 0);
                    }
        if (dv.ver >= 90)
            for (unsigned simd : {8u, 16u})
                for (int ps = 0; ps < 2; ++ps) {
                    eu::RtMsg m;
                    m.bti = 5, m.simd = simd, m.per_sample = ps;
                    check(g, "rt read", eu::rt_read(m, g), RC, brw_fb_read_desc(d, 5, 0, simd, ps));
                }
        // sampler: message numbers of sampler_msg_type()
        struct { eu::Sample op; unsigned hw, from; } const st[] = {
            {eu::Sample::kSample, GFX5_SAMPLER_MESSAGE_SAMPLE, 0}, {eu::Sample::kCompare, GFX5_SAMPLER_MESSAGE_SAMPLE_COMPARE, 0},
            {eu::Sample::kBias, GFX5_SAMPLER_MESSAGE_SAMPLE_BIAS, 0}, {eu::Sample::kBiasCompare, GFX5_SAMPLER_MESSAGE_SAMPLE_BIAS_COMPARE, 0},
            {eu::Sample::kLod, GFX5_SAMPLER_MESSAGE_SAMPLE_LOD, 0}, {eu::Sample::kLodCompare, GFX5_SAMPLER_MESSAGE_SAMPLE_LOD_COMPARE, 0},
            {eu::Sample::kLz, GFX9_SAMPLER_MESSAGE_SAMPLE_LZ, 90}, {eu::Sample::kCompareLz, GFX9_SAMPLER_MESSAGE_SAMPLE_C_LZ, 90},
            {eu::Sample::kResinfo, GFX5_SAMPLER_MESSAGE_SAMPLE_RESINFO, 0}, {eu::Sample::kDerivs, GFX5_SAMPLER_MESSAGE_SAMPLE_DERIVS, 0},
            {eu::Sample::kDerivCompare, HSW_SAMPLER_MESSAGE_SAMPLE_DERIV_COMPARE, 75}, {eu::Sample::kLd, GFX5_SAMPLER_MESSAGE_SAMPLE_LD, 0},
            {eu::Sample::kLdLz, GFX9_SAMPLER_MESSAGE_SAMPLE_LD_LZ, 90}, {eu::Sample::kLd2dmsW, GFX9_SAMPLER_MESSAGE_SAMPLE_LD2DMS_W, 90},
            {eu::Sample::kLd2dms, GFX7_SAMPLER_MESSAGE_SAMPLE_LD2DMS, 0}, {eu::Sample::kLd2dss, GFX7_SAMPLER_MESSAGE_SAMPLE_LD2DSS, 0},
            {eu::Sample::kLdMcs, GFX7_SAMPLER_MESSAGE_SAMPLE_LD_MCS, 0}, {eu::Sample::kQueryLod, GFX5_SAMPLER_MESSAGE_LOD, 0},
            {eu::Sample::kGather4, GFX7_SAMPLER_MESSAGE_SAMPLE_GATHER4, 0}, {eu::Sample::kGather4C, GFX7_SAMPLER_MESSAGE_SAMPLE_GATHER4_C, 0},
            {eu::Sample::kGather4Po, GFX7_SAMPLER_MESSAGE_SAMPLE_GATHER4_PO, 0}, {eu::Sample::kGather4PoC, GFX7_SAMPLER_MESSAGE_SAMPLE_GATHER4_PO_C, 0},
            {eu::Sample::kSampleInfo, GFX6_SAMPLER_MESSAGE_SAMPLE_SAMPLEINFO, 0}};
        static_assert(sizeof(st) / sizeof(st[0]) == eu::kSamples);
        for (const auto& s : st)
            for (unsigned simd : {8u, 16u})
                for (unsigned smp = 0; smp < 16; ++smp) {
                    eu::SamplerMsg m;
                    m.op = s.op, m.simd = simd, m.bti = 11 * smp, m.sampler = smp;
                    const eu::Msg r = eu::sampler(m, g);
                    if (dv.ver < s.from) absent(g, "sampler", r);
                    else check(g, "sampler", r, BRW_SFID_SAMPLER, brw_sampler_desc(d, 11 * smp, smp, s.hw, simd == 8 ? BRW_SAMPLER_SIMD_MODE_SIMD8 : BRW_SAMPLER_SIMD_MODE_SIMD16, 0));
                }
        // URB and pixel interpolator
        if (dv.ver >= 80)
            for (unsigned op : {7u, 8u})
                for (unsigned off : {0u, 1u, 100u, 2047u})
                    for (int k = 0; k < 4; ++k)
                        check(g, "urb", eu::urb(eu::Urb(op), off, k & 1, k & 2, g), BRW_SFID_URB, brw_urb_desc(d, op, k & 1, k & 2, off));
        for (unsigned mode = 0; mode < 4; ++mode)
            for (int k = 0; k < (dv.ver >= 110 ? 16 : 8); ++k)
                check(g, "pixel interp", eu::pixel_interp(eu::Interp(mode), 0x5a, k & 1, k & 8, k & 2 ? 16 : 8, k & 4 ? 16 : 0, g),
                      GFX7_SFID_PIXEL_INTERPOLATOR, 0x5a | brw_pixel_interp_desc(d, mode, k & 1, k & 8, (k & 2) != 0, (k & 4) != 0));
        // messages emitted as whole instructions
        void* mem = ralloc_context(nullptr);
        auto emit = [&](auto&& f) {
            static brw_codegen p;
            p = brw_codegen{};
            brw_init_codegen(d, &p, mem);
            f(&p);
            return p.store[0];
        };
        const uint32_t lengths = ~((0xfu << 25) | (0x1fu << 20) | (1u << 19)); // function control only
        for (int commit = 0; commit < 2; ++commit)
            for (unsigned bti : {0u, 254u}) {
                if (bti && dv.ver < 110) continue;
                const brw_inst i = emit([&](brw_codegen* p) { brw_memory_fence(p, brw_vec1_grf(4, 0), brw_vec1_grf(0, 0), BRW_OPCODE_SEND, (brw_message_target)DC0, commit, bti); });
                check(g, "fence", eu::hdc_fence(commit, bti, g), brw_inst_sfid(d, &i), brw_inst_send_desc(d, &i) & lengths);
                if (bti) continue;
                const brw_inst r = emit([&](brw_codegen* p) { brw_memory_fence(p, brw_vec1_grf(4, 0), brw_vec1_grf(0, 0), BRW_OPCODE_SEND, (brw_message_target)RC, commit, 0); });
                check(g, "render fence", eu::render_fence(commit, g), brw_inst_sfid(d, &r), brw_inst_send_desc(d, &r) & lengths);
            }
        const brw_inst bar = emit([&](brw_codegen* p) { brw_barrier(p, brw_vec8_grf(2, 0)); });
        check(g, "barrier", eu::gateway(eu::Gateway::kBarrier, g), brw_inst_sfid(d, &bar), brw_inst_send_desc(d, &bar) & lengths);
        ralloc_free(mem);
        absent(g, "lsc", eu::lsc(eu::LscMsg{}, g));
        printf("%s: %d checks\n", g.name, checks - before);
    }
    printf("legacy messages: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
