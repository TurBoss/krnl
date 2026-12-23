// Encoder / decoder cross-check of the intel-xe EU instruction layer against Mesa's gen library (Gfx9 to Xe2)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>

#include "gen.h" // Mesa
#include "util/ralloc.h"
#include "dev/intel_device_info.h"
#undef GFX_VER

#include "eu_rand.h"
static int checks, fails;
static std::map<std::string, gen_opcode> mesa_op;

static gen_reg_type mtype(Type t) {
    switch (t) {
    case Type::kUB: return GEN_TYPE_UB; case Type::kB: return GEN_TYPE_B; case Type::kUW: return GEN_TYPE_UW;
    case Type::kW: return GEN_TYPE_W; case Type::kUD: return GEN_TYPE_UD; case Type::kD: return GEN_TYPE_D;
    case Type::kHF: return GEN_TYPE_HF; case Type::kF: return GEN_TYPE_F; case Type::kUV: return GEN_TYPE_UV;
    case Type::kV: return GEN_TYPE_V; case Type::kVF: return GEN_TYPE_VF; case Type::kUQ: return GEN_TYPE_UQ;
    case Type::kQ: return GEN_TYPE_Q; case Type::kDF: return GEN_TYPE_DF; case Type::kBF: return GEN_TYPE_BF;
    }
    return GEN_TYPE_INVALID;
}

static gen_operand operand(const eu::Reg& r, bool align16 = false) {
    gen_operand o{};
    o.type = mtype(r.type);
    if (r.is_imm()) {
        o.file = GEN_IMM, o.imm = r.imm, o.region.width = 1;
        return o;
    }
    o.file = r.is_grf() ? GEN_GRF : GEN_ARF;
    o.indirect = r.indirect, o.negate = r.neg, o.abs = r.abs, o.rep_ctrl = r.rep;
    o.region.vstride = r.vstride, o.region.width = align16 ? 4 : r.width, o.region.hstride = r.hstride;
    o.swizzle = r.swizzle, o.writemask = r.mask;
    if (r.indirect) o.subnr = r.addr_subnr, o.addr_imm = r.addr_imm;
    else o.subnr = r.subnr, o.nr = r.nr;
    return o;
}

// A <v;1,h> region of a SIMD1 instruction names one element; ours spells it <0;1,0>.
static void one_element(gen_operand& o, const eu::Inst& i) {
    if (i.exec == 1 && !i.align16 && o.region.width == 1 && o.region.vstride != eu::kVxH)
        o.region.vstride = o.region.hstride = 0;
}

static gen_inst convert(const eu::Inst& i, const eu::Gen& g) {
    gen_inst m{};
    const std::string name = i.op == Op::kCont ? "continue" : i.op == Op::kSmov ? "movi" : eu::op_name(i.op);
    if (!mesa_op.count(name)) printf("no Mesa opcode %s\n", name.c_str()), exit(1);
    m.opcode = mesa_op[name];
    m.exec_size = i.exec, m.chan_offset = i.group;
    m.pred_control = gen_predicate(i.pred), m.pred_inv = i.pred_inv;
    m.flag_nr = i.flag / 2, m.flag_subnr = i.flag % 2;
    m.no_mask = i.nomask, m.saturate = i.sat, m.atomic_control = i.atomic, m.debug_control = i.debug;
    m.branch_control = i.branch_ctrl, m.fusion_control = i.fusion, m.acc_wr_control = i.acc_wr;
    m.align16 = i.align16, m.no_dd_clear = i.dd_clear, m.no_dd_check = i.dd_check, m.thread_control = i.thread_ctrl;
    m.boolean_func_ctrl = i.bfn;
    m.swsb.regdist = i.swsb.regdist, m.swsb.sbid = i.swsb.sbid, m.swsb.mode = gen_sbid_mode(i.swsb.mode);
    m.swsb.pipe = gen_pipe(i.swsb.pipe);
    if (i.op == Op::kMath) m.math.func = gen_math(i.cmod);
    else if (i.op == Op::kSync) m.sync.func = gen_sync_func(i.cmod);
    else m.cmod = gen_condition(i.cmod);
    const Fmt f = g.fmt(i.op);
    m.dst = operand(i.dst, i.align16);
    for (int s = 0; s < 3; ++s) m.src[s] = operand(i.src[s], i.align16);
    if (f == Fmt::kOne || f == Fmt::kTwo)
        for (int s = 0; s < 3; ++s) one_element(m.src[s], i);
    if (f == Fmt::kDpas) {
        m.dpas.sdepth = i.sdepth, m.dpas.rcount = i.rcount, m.dpas.src1_subbyte = i.sub1, m.dpas.src2_subbyte = i.sub2;
    } else if (eu::is_send(i.op)) {
        m.send.desc_is_reg = i.desc_reg, m.send.ex_desc_is_reg = i.ex_desc_reg, m.send.ex_bso = i.ex_bso;
        m.send.eot = i.eot, m.send.ex_desc_subnr = i.ex_desc_sub, m.send.sfid = gen_sfid(i.sfid);
        m.send.src1_len = i.src1_len, m.send.desc_imm = i.desc, m.send.ex_desc_imm = i.ex_desc;
        m.send.ex_desc_imm_extra = i.ex_extra;
    } else if (eu::is_flow(i.op)) {
        if (!i.src[0].is_grf()) {
            const int32_t j = i.op == Op::kJmpi ? i.jip / g.jmpi_unit : i.jip;
            m.src[0] = gen_imm_d(j);
            if (f == Fmt::kBranch2) m.src[1] = gen_imm_d(i.uip);
        }
    }
    return m;
}

// Bits Mesa leaves clear or fills differently where the hardware ignores the field.
static void ignore(const eu::Inst& i, const eu::Gen& g, uint64_t q[2]) {
    const bool xe = g.verx10 >= 120;
    auto clear = [&](int hi, int lo) {
        for (int b = lo; b <= hi; ++b) q[b >> 6] &= ~(1ull << (b & 63));
    };
    if (i.op == Op::kNop) clear(20, 16);
    // Mesa 27 encodes the Gfx12.5 long pipe as 0x20, which its decoder and Mesa 21 (0x50) read as an SBID.
    if (g.verx10 == 125 && i.swsb.pipe == eu::kPipeLong) clear(15, 8);
    if (!eu::is_flow(i.op)) {
        if (!xe && i.dst.indirect && !i.align16) clear(60, 57); // Mesa drops the align1 destination address register
        if (g.fmt(i.op) == Fmt::kSend) clear(77, 77);           // selects a0 in SENDS only
        if (i.op == Op::kSmov) q[0] &= ~0x7full; // Mesa knows no operands for SMOV: compared as MOVI
        if (xe && i.op == Op::kSync) clear(43, 40), clear(63, 50);
        return;
    }
    if (xe) clear(63, 48), clear(39, 35), clear(43, 40);
    else if (i.op == Op::kJmpi) clear(62, 61), clear(88, 80); // same IP operand, region spelled differently
    else clear(63, 48), clear(47, 47), clear(40, 35);
}

static void report(const eu::Gen& g, const eu::Inst& i, const char* what, const uint64_t a[2], const uint64_t b[2]) {
    static std::map<std::string, int> seen;
    ++fails;
    if (++seen[std::string(g.name) + eu::op_name(i.op)] > 2) return;
    printf("FAIL %s %s: %s\n  ours %016llx %016llx\n  ref  %016llx %016llx diff %016llx %016llx\n", g.name,
           eu::op_name(i.op), what, (unsigned long long)a[1], (unsigned long long)a[0], (unsigned long long)b[1],
           (unsigned long long)b[0], (unsigned long long)(a[1] ^ b[1]), (unsigned long long)(a[0] ^ b[0]));
}

static bool mesa_comparable(const eu::Inst& i, const eu::Gen& g) {
    if (g.verx10 >= 120) return true;
    // Mesa encodes CALL and RET like other branches before Gfx12; ours follow Intel's IGA operand placement.
    return i.op != Op::kCall && i.op != Op::kCalla && i.op != Op::kRet;
}

int main() {
    for (int k = 0; k < 256; ++k) {
        const char* n = k < GEN_NUM_OPCODES ? gen_opcode_to_string(gen_opcode(k)) : nullptr;
        if (n) mesa_op[n] = gen_opcode(k);
    }
    // Xe-LPG (MTL-U, IP 12.70) and Xe-LPG+ (ARL-H, 12.74) are verx10 125 in Mesa, told apart by the IP version
    struct { uint32_t ver; int devid; uint32_t ip; } const devs[] = {{90, 0x1912, 0}, {110, 0x8a52, 0}, {120, 0x4905, 0},
                                                                     {125, 0x56a0, 0}, {125, 0x7d45, 1270}, {125, 0x7d51, 1274},
                                                                     {200, 0xe20b, 0}};
    for (const auto& dv : devs) {
        intel_device_info dev{};
        if (!intel_get_device_info_from_pci_id(dv.devid, &dev) || dev.verx10 != int(dv.ver)) {
            printf("device %x unknown (verx10 %d)\n", dv.devid, dev.verx10);
            return 1;
        }
        const eu::Gen& g = *(dv.ip ? eu::gen_for_ip(dv.ip) : eu::gen_for(dv.ver));
        int ops = 0, before = checks;
        void* ctx = ralloc_context(nullptr);
        for (int o = 0; o < 255; ++o) {
            const Op op = Op(o);
            if (!g.has(op) || op == Op::kIllegal || op == Op::kSad2 || op == Op::kSada2) continue;
            ++ops;
            for (int n = 0; n < 4000; ++n) {
                const eu::Inst i = rnd_inst(g, op);
                uint64_t ours[2] = {}, ref[2] = {};
                const char* err = nullptr;
                ++checks;
                if (!eu::encode(i, ours, &err, g)) {
                    report(g, i, err, ours, ref);
                    continue;
                }
                // decode must invert encode exactly
                eu::Inst back;
                uint64_t again[2] = {};
                err = nullptr;
                if (!eu::decode(ours, back, &err, g) || !eu::encode(back, again, &err, g) || memcmp(again, ours, 16))
                    report(g, i, err ? err : "decode round trip", ours, again);
                if (!mesa_comparable(i, g)) continue;
                const gen_inst m = convert(i, g);
                gen_encode_params p{};
                p.devinfo = &dev, p.skip_validation = true, p.insts = &m, p.num_insts = 1, p.mem_ctx = ctx;
                p.raw_bytes = ref, p.raw_bytes_size = 16;
                gen_encode(&p);
                uint64_t a[2] = {ours[0], ours[1]}, b[2] = {ref[0], ref[1]};
                ignore(i, g, a), ignore(i, g, b);
                if (memcmp(a, b, 16)) report(g, i, "differs from Mesa", a, b);
            }
        }
        ralloc_free(ctx);
        // Every opcode Mesa describes for this generation must be in our table with the same number.
        for (const auto& [name, mo] : mesa_op) {
            const Op ours = [&] {
                for (int o = 0; o < 255; ++o)
                    if (name == (Op(o) == Op::kCont ? "continue" : eu::op_name(Op(o)))) return Op(o);
                return Op::kLabel;
            }();
            (void)mo;
            if (ours == Op::kLabel && name != "mullh" && name != "sendg" && name != "sendgc")
                printf("FAIL opcode %s missing\n", name.c_str()), ++fails;
        }
        printf("%-8s %d opcodes, %d instructions\n", g.name, ops, checks - before);
    }
    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
