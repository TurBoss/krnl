// Encoder / decoder cross-check of the intel-xe EU instruction layer against Mesa's elk library (Gfx4 to Gfx8)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <string>
#include <vector>

#include "util/macros.h"
#include "dev/intel_device_info.h"
#include "elk_eu_defines.h"
#include "elk_reg_type.h"
#include "elk_reg.h"
#include "elk_inst.h"
#include "elk_isa_info.h"
#include "elk_eu.h"
#include "util/ralloc.h"
#include "eu_rand.h"
#include "drivers/intel-xe/eu/msg.h"

static int checks, fails;
static std::map<std::string, int> elk_op; // name -> enum elk_opcode

static elk_reg_type etype(Type t) {
    switch (t) {
    case Type::kUB: return ELK_REGISTER_TYPE_UB; case Type::kB: return ELK_REGISTER_TYPE_B;
    case Type::kUW: return ELK_REGISTER_TYPE_UW; case Type::kW: return ELK_REGISTER_TYPE_W;
    case Type::kUD: return ELK_REGISTER_TYPE_UD; case Type::kD: return ELK_REGISTER_TYPE_D;
    case Type::kHF: return ELK_REGISTER_TYPE_HF; case Type::kF: return ELK_REGISTER_TYPE_F;
    case Type::kUV: return ELK_REGISTER_TYPE_UV; case Type::kV: return ELK_REGISTER_TYPE_V;
    case Type::kVF: return ELK_REGISTER_TYPE_VF; case Type::kUQ: return ELK_REGISTER_TYPE_UQ;
    case Type::kQ: return ELK_REGISTER_TYPE_Q; case Type::kDF: return ELK_REGISTER_TYPE_DF;
    default: return ELK_REGISTER_TYPE_NF;
    }
}
static unsigned log2u(unsigned v) { return v ? __builtin_ctz(v) : 0; }
static unsigned strd(unsigned v) { return v ? __builtin_ctz(v) + 1 : 0; }
static unsigned vstr(unsigned v) { return v == eu::kVxH ? 15 : strd(v); }
static elk_reg_file efile(File f) { // our values are the hardware codes of Gfx4 to Gfx8
    return f == File::kArf ? ELK_ARCHITECTURE_REGISTER_FILE : f == File::kGrf ? ELK_GENERAL_REGISTER_FILE
         : f == File::kMrf ? ELK_MESSAGE_REGISTER_FILE : ELK_IMMEDIATE_VALUE;
}

// The same instruction written with elk's field setters, independent of gen.cc.
#define SRC(N)                                                                                                        \
    static void set_src##N(const intel_device_info* d, elk_inst* e, const eu::Inst& i) {                              \
        const eu::Reg& r = i.src[N];                                                                                  \
        elk_inst_set_src##N##_file_type(d, e, efile(r.file), etype(r.type));                                          \
        if (r.is_imm()) {                                                                                             \
            if (eu::type_size(r.type) == 8 || i.op == Op::kDim) elk_inst_set_imm_uq(d, e, r.imm);                                         \
            else elk_inst_set_imm_ud(d, e, uint32_t(r.imm));                                                          \
            return;                                                                                                   \
        }                                                                                                             \
        elk_inst_set_src##N##_negate(d, e, r.neg), elk_inst_set_src##N##_abs(d, e, r.abs);                            \
        elk_inst_set_src##N##_address_mode(d, e, r.indirect), elk_inst_set_src##N##_vstride(d, e, vstr(r.vstride));   \
        if (r.indirect) {                                                                                             \
            elk_inst_set_src##N##_ia_subreg_nr(d, e, r.addr_subnr);                                                   \
            if (i.align16) elk_inst_set_src##N##_ia16_addr_imm(d, e, r.addr_imm & 0x3ff & (d->ver < 8 ? 0x3f0 : ~0)); \
            else elk_inst_set_src##N##_ia1_addr_imm(d, e, r.addr_imm & 0x3ff);                                        \
        } else {                                                                                                      \
            elk_inst_set_src##N##_da_reg_nr(d, e, r.nr);                                                              \
            if (i.align16) elk_inst_set_src##N##_da16_subreg_nr(d, e, r.subnr / 16);                                  \
            else elk_inst_set_src##N##_da1_subreg_nr(d, e, r.subnr);                                                  \
        }                                                                                                             \
        if (i.align16) {                                                                                              \
            elk_inst_set_src##N##_da16_swiz_x(d, e, r.swizzle & 3);                                                   \
            elk_inst_set_src##N##_da16_swiz_y(d, e, r.swizzle >> 2 & 3);                                              \
            elk_inst_set_src##N##_da16_swiz_z(d, e, r.swizzle >> 4 & 3);                                              \
            elk_inst_set_src##N##_da16_swiz_w(d, e, r.swizzle >> 6 & 3);                                              \
        } else {                                                                                                      \
            elk_inst_set_src##N##_width(d, e, log2u(r.width)), elk_inst_set_src##N##_hstride(d, e, strd(r.hstride));  \
        }                                                                                                             \
    }
SRC(0)
SRC(1)

static void set_dst(const intel_device_info* d, elk_inst* e, const eu::Inst& i) {
    const eu::Reg& r = i.dst;
    elk_inst_set_dst_file_type(d, e, efile(r.file), etype(r.type));
    elk_inst_set_dst_address_mode(d, e, r.indirect), elk_inst_set_dst_hstride(d, e, strd(r.hstride ? r.hstride : 1));
    if (r.indirect) {
        elk_inst_set_dst_ia_subreg_nr(d, e, r.addr_subnr);
        if (i.align16 && d->ver >= 8) elk_inst_set_dst_ia16_addr_imm(d, e, r.addr_imm & 0x3ff);
        else if (i.align16) elk_inst_set_dst_ia16_addr_imm(d, e, r.addr_imm >> 4 & 0x3f);
        else elk_inst_set_dst_ia1_addr_imm(d, e, r.addr_imm & 0x3ff);
    } else {
        elk_inst_set_dst_da_reg_nr(d, e, r.nr);
        if (i.align16) elk_inst_set_dst_da16_subreg_nr(d, e, r.subnr / 16);
        else elk_inst_set_dst_da1_subreg_nr(d, e, r.subnr);
    }
    if (i.align16) elk_inst_set_da16_writemask(d, e, r.mask);
}

static void set_3src(const intel_device_info* d, elk_inst* e, const eu::Inst& i) {
    elk_inst_set_3src_a16_dst_writemask(d, e, i.dst.mask), elk_inst_set_3src_dst_reg_nr(d, e, i.dst.nr);
    elk_inst_set_3src_a16_dst_subreg_nr(d, e, i.dst.subnr / 4);
    if (d->ver == 6) elk_inst_set_3src_a16_dst_reg_file(d, e, i.dst.file == File::kMrf);
    if (d->ver >= 7) {
        elk_inst_set_3src_a16_dst_hw_type(d, e, elk_reg_type_to_a16_hw_3src_type(d, etype(i.dst.type)));
        elk_inst_set_3src_a16_src_hw_type(d, e, elk_reg_type_to_a16_hw_3src_type(d, etype(i.src[0].type)));
    }
#define S3(N)                                                                                                         \
    elk_inst_set_3src_src##N##_reg_nr(d, e, i.src[N].nr), elk_inst_set_3src_a16_src##N##_subreg_nr(d, e, i.src[N].subnr / 4); \
    elk_inst_set_3src_a16_src##N##_swizzle(d, e, i.src[N].rep ? 0 : i.src[N].swizzle), elk_inst_set_3src_a16_src##N##_rep_ctrl(d, e, i.src[N].rep); \
    elk_inst_set_3src_src##N##_negate(d, e, i.src[N].neg), elk_inst_set_3src_src##N##_abs(d, e, i.src[N].abs)
    S3(0);
    S3(1);
    S3(2);
    if (d->ver >= 8) {
        elk_inst_set_3src_a16_src1_type(d, e, i.src[1].type == Type::kHF);
        elk_inst_set_3src_a16_src2_type(d, e, i.src[2].type == Type::kHF);
        elk_inst_set_3src_a16_flag_reg_nr(d, e, i.flag / 2);
        elk_inst_set_3src_a16_flag_subreg_nr(d, e, i.flag % 2);
    } else {
        if (d->ver >= 7) elk_inst_set_3src_a16_flag_reg_nr(d, e, i.flag / 2);
        elk_inst_set_3src_a16_flag_subreg_nr(d, e, i.flag % 2);
    }
}

static bool reference(const elk_isa_info* isa, const eu::Gen& g, const eu::Inst& i, uint64_t out[2]) {
    const intel_device_info* d = isa->devinfo;
    elk_inst inst{};
    elk_inst* e = &inst;
    const auto it = elk_op.find(eu::op_name(i.op));
    if (it == elk_op.end() || !elk_opcode_desc(isa, elk_opcode(it->second))) return false;
    elk_inst_set_opcode(isa, e, elk_opcode(it->second));
    const Fmt f = g.fmt(i.op);
    if (f != Fmt::kPlain) {
        const bool three = f == Fmt::kThree;
        elk_inst_set_access_mode(d, e, i.align16), elk_inst_set_exec_size(d, e, log2u(i.exec));
        elk_inst_set_qtr_control(d, e, i.group / 8);
        if (d->ver >= 7) {
            if (three) elk_inst_set_3src_a16_nib_ctrl(d, e, i.group / 4 % 2);
            else elk_inst_set_nib_control(d, e, i.group / 4 % 2);
        }
        elk_inst_set_pred_control(d, e, i.pred), elk_inst_set_pred_inv(d, e, i.pred_inv);
        if (!three) {
            elk_inst_set_flag_subreg_nr(d, e, i.flag % 2);
            if (d->ver >= 7) elk_inst_set_flag_reg_nr(d, e, i.flag / 2);
        }
        elk_inst_set_mask_control(d, e, i.nomask), elk_inst_set_saturate(d, e, i.sat);
        elk_inst_set_debug_control(d, e, i.debug), elk_inst_set_thread_control(d, e, i.thread_ctrl);
        elk_inst_set_no_dd_clear(d, e, i.dd_clear), elk_inst_set_no_dd_check(d, e, i.dd_check);
        if (d->ver >= 6) elk_inst_set_acc_wr_control(d, e, i.acc_wr);
        else if (d->verx10 >= 45) elk_inst_set_mask_control_ex(d, e, i.mask_ex);
        elk_inst_set_cond_modifier(d, e, i.cmod);
        if (eu::is_send(i.op)) {
            elk_inst_set_cond_modifier(d, e, 0);
            if (d->ver < 6) elk_inst_set_base_mrf(d, e, i.base_mrf);
            elk_inst_set_sfid(d, e, i.sfid);
            set_dst(d, e, i), set_src0(d, e, i);
            elk_inst_set_src1_file_type(d, e, i.desc_reg ? ELK_ARCHITECTURE_REGISTER_FILE : ELK_IMMEDIATE_VALUE,
                                        ELK_REGISTER_TYPE_UD);
            if (i.desc_reg) elk_inst_set_src1_da_reg_nr(d, e, ELK_ARF_ADDRESS);
            else elk_inst_set_send_desc(d, e, i.desc);
            elk_inst_set_eot(d, e, i.eot);
        } else if (three) {
            set_3src(d, e, i);
        } else {
            eu::Inst n = i; // <v;1,h> of a SIMD1 instruction names one element: spelled <0;1,0>
            for (eu::Reg& r : n.src)
                if (i.exec == 1 && !i.align16 && r.width == 1 && r.vstride != eu::kVxH) r.vstride = r.hstride = 0;
            set_dst(d, e, n), set_src0(d, e, n);
            if (i.op == Op::kWait) // as elk_WAIT() does
                elk_inst_set_src1_file_type(d, e, ELK_ARCHITECTURE_REGISTER_FILE, ELK_REGISTER_TYPE_F),
                    elk_inst_set_src1_vstride(d, e, 4), elk_inst_set_src1_width(d, e, 3), elk_inst_set_src1_hstride(d, e, 1);
            else if (f == Fmt::kTwo) set_src1(d, e, n);
            else if (n.src[0].is_imm() && eu::type_size(n.src[0].type) < 8) // as elk_set_src0() does
                elk_inst_set_src1_reg_hw_type(d, e, elk_inst_src0_reg_hw_type(d, e));
        }
    }
    out[0] = inst.data[0], out[1] = inst.data[1];
    return true;
}

static void report(const eu::Gen& g, const char* name, const char* what, const uint64_t a[2], const uint64_t b[2]) {
    static std::map<std::string, int> seen;
    ++fails;
    if (++seen[std::string(g.name) + name + what] > 2) return;
    printf("FAIL %s %s: %s\n  ours %016llx %016llx\n  ref  %016llx %016llx diff %016llx %016llx\n", g.name, name, what,
           (unsigned long long)a[1], (unsigned long long)a[0], (unsigned long long)b[1], (unsigned long long)b[0],
           (unsigned long long)(a[1] ^ b[1]), (unsigned long long)(a[0] ^ b[0]));
}

// Branch targets as elk reads them, in the units of the instruction.
static void check_branch(const elk_isa_info* isa, const eu::Gen& g, const eu::Inst& i, const uint64_t ours[2]) {
    const intel_device_info* d = isa->devinfo;
    elk_inst e{};
    e.data[0] = ours[0], e.data[1] = ours[1];
    if (i.src[0].is_grf()) return;
    int32_t jip = 0, uip = 0;
    bool two = false;
    const int32_t unit = i.op == Op::kJmpi || i.op == Op::kCall || i.op == Op::kCalla ? g.jmpi_unit : g.jump_unit;
    if (i.op == Op::kJmpi || i.op == Op::kCall || i.op == Op::kCalla) {
        jip = elk_inst_imm_d(d, &e);
    } else if (d->ver < 6) {
        jip = elk_inst_gfx4_jump_count(d, &e);
    } else if (d->ver == 6 && (i.op == Op::kIf || i.op == Op::kElse || i.op == Op::kEndif || i.op == Op::kWhile)) {
        jip = elk_inst_gfx6_jump_count(d, &e);
    } else {
        jip = elk_inst_jip(d, &e);
        two = i.op == Op::kBreak || i.op == Op::kCont || i.op == Op::kHalt || i.op == Op::kBrc || i.op == Op::kGoto ||
              (d->ver >= 7 && i.op == Op::kIf) || (d->ver >= 8 && i.op == Op::kElse);
        if (two) uip = elk_inst_uip(d, &e);
    }
    const uint64_t a[2] = {uint64_t(i.jip / unit), uint64_t(two ? i.uip / unit : 0)}, b[2] = {uint64_t(int64_t(jip)), uint64_t(int64_t(uip))};
    if (elk_inst_opcode(isa, &e) != elk_opcode(elk_op[eu::op_name(i.op)]) || memcmp(a, b, 16))
        report(g, eu::op_name(i.op), "branch target", a, b);
}

static void expected(const elk_isa_info* isa, const eu::Gen& g, const std::string& dir) {
    DIR* dp = opendir(dir.c_str());
    if (!dp) {
        printf("FAIL %s missing\n", dir.c_str()), ++fails;
        return;
    }
    int lines = 0, plain = 0;
    while (dirent* de = readdir(dp)) {
        const std::string name = de->d_name;
        if (name.size() < 9 || name.substr(name.size() - 9) != ".expected") continue;
        FILE* fp = fopen((dir + "/" + name).c_str(), "r");
        uint8_t b[16];
        for (;;) {
            int k = 0;
            for (unsigned v; k < 16 && fscanf(fp, "%x", &v) == 1; ++k) b[k] = uint8_t(v);
            if (k < 16) break;
            ++lines, ++checks;
            uint64_t q[2], again[2] = {}, ref[2] = {};
            memcpy(q, b, 16);
            if ((q[0] & 0x7f) == 48) q[1] = g.verx10 >= 80 ? 0x008d000038000000 : 0x008d000000000000; // WAIT ignores src1: the null operand elk_WAIT() emits
            eu::Inst i;
            const char* err = nullptr;
            if (!eu::decode(q, i, &err, g)) {
                report(g, name.c_str(), err ? err : "decode", q, again);
                continue;
            }
            if (!eu::encode(i, again, &err, g)) {
                report(g, name.c_str(), err ? err : "encode", q, again);
                continue;
            }
            if (i.op == Op::kJmpi && !i.src[0].is_grf()) again[0] = (again[0] & ~(7ull << 44)) | (q[0] & 7ull << 44); // UD or D immediate
            if (memcmp(q, again, 16)) report(g, name.c_str(), "expected file", again, q);
            if (eu::is_flow(i.op)) {
                check_branch(isa, g, i, q);
            } else if (reference(isa, g, i, ref)) {
                ++plain;
                if (memcmp(q, ref, 16)) report(g, name.c_str(), "decoded fields", q, ref);
            }
        }
        fclose(fp);
    }
    closedir(dp);
    printf("  %s: %d instructions, %d rebuilt by elk setters from the decoded fields\n", dir.c_str() + dir.rfind('/') + 1, lines, plain);
}

// Random structured programs: the branches elk emits and patches against assemble().
static void gen_block(std::vector<eu::Inst>& p, int depth, bool loop, int& left) {
    for (int n = 1 + rnd(3); n > 0 && left > 0; --n) {
        --left;
        eu::Inst i;
        i.exec = 8;
        const uint32_t pick = rnd(6);
        if (pick < 2 && depth < 5) {
            const bool is_if = pick == 0;
            i.op = is_if ? Op::kIf : Op::kDo, i.pred = is_if;
            p.push_back(i);
            const size_t body = p.size();
            gen_block(p, depth + 1, loop || !is_if, left);
            if (p.size() == body) p.push_back(eu::Inst{}); // elk asserts on empty loops
            if (is_if && coin()) {
                i.op = Op::kElse, i.pred = 0;
                p.push_back(i);
                gen_block(p, depth + 1, loop, left);
            }
            i.op = is_if ? Op::kEndif : Op::kWhile, i.pred = !is_if;
            p.push_back(i);
        } else if (pick == 2 && loop) {
            i.op = coin() ? Op::kBreak : Op::kCont, i.pred = 1;
            p.push_back(i);
        } else {
            i.op = Op::kNop;
            p.push_back(i);
        }
    }
}

static void flow_programs(const elk_isa_info* isa, const eu::Gen& g) {
    const intel_device_info* d = isa->devinfo;
    int insts = 0;
    for (int n = 0; n < 1000; ++n) {
        std::vector<eu::Inst> v;
        int left = 30;
        gen_block(v, 0, false, left);
        void* mem = ralloc_context(nullptr);
        elk_codegen* p = rzalloc(mem, elk_codegen);
        elk_init_codegen(isa, p, mem);
        elk_set_default_exec_size(p, ELK_EXECUTE_8);
        gpu::Vec<eu::Inst> prog;
        for (const eu::Inst& i : v) {
            prog.push(i);
            elk_inst* e = nullptr;
            switch (i.op) {
            case Op::kIf: e = elk_IF(p, ELK_EXECUTE_8); break;
            case Op::kElse: elk_ELSE(p); break;
            case Op::kEndif: elk_ENDIF(p); break;
            case Op::kDo: elk_DO(p, ELK_EXECUTE_8); break;
            case Op::kWhile: e = elk_WHILE(p), elk_inst_set_pred_control(d, e, ELK_PREDICATE_NORMAL); break;
            case Op::kBreak: e = elk_BREAK(p), elk_inst_set_pred_control(d, e, ELK_PREDICATE_NORMAL); break;
            case Op::kCont: e = elk_CONT(p), elk_inst_set_pred_control(d, e, ELK_PREDICATE_NORMAL); break;
            default: elk_NOP(p); break;
            }
        }
        elk_set_uip_jip(p, 0);
        unsigned size = 0;
        const unsigned* ref = elk_get_program(p, &size);
        gpu::Vec<uint32_t> out;
        ++checks;
        if (const char* e = eu::assemble(prog, out, g)) {
            const uint64_t z[2] = {};
            report(g, "flow", e, z, z);
        } else if (out.size() * 4 != size) {
            const uint64_t a[2] = {out.size() * 4, 0}, b[2] = {size, 0};
            report(g, "flow", "program size", a, b);
        } else {
            for (size_t k = 0; k < out.size(); k += 4, ++insts) {
                uint64_t a[2], b[2];
                memcpy(a, out.data() + k, 16), memcpy(b, ref + k, 16);
                eu::Inst back;
                const char* err = nullptr;
                eu::decode(a, back, &err, g);
                // elk emits the one element IP operand as <0;1,0>, its assembler test files have <4;1,0>.
                if (eu::is_flow(back.op) && (a[1] >> 5 & 0xff) == 0xa0 && !(b[1] >> 16 & 0x1f1f & 0x1f0)) a[1] &= ~0x1f00000ull;
                if (memcmp(a, b, 16)) report(g, eu::op_name(back.op), "flow program", a, b);
            }
        }
        ralloc_free(mem);
    }
    printf("  1000 structured programs, %d instructions\n", insts);
}

#include "gfx6_msg.inc"

int main(int argc, char** argv) {
    const std::string tests = argc > 1 ? argv[1] : std::string(getenv("HOME")) + "/src/mesa/src/intel/compiler/elk/tests/gen";
    struct { uint32_t ver; int devid; const char* dir; } const devs[] = {
        {40, 0x2a02, "4"}, {45, 0x2a42, "4.5"}, {50, 0x0042, "5"}, {60, 0x0102, "6"},
        {70, 0x0152, "7"}, {75, 0x0412, "7.5"}, {80, 0x1616, "8"}};
    for (const auto& dv : devs) {
        intel_device_info dev{};
        if (!intel_get_device_info_from_pci_id(dv.devid, &dev) || dev.verx10 != int(dv.ver)) {
            printf("device %x unknown (verx10 %d)\n", dv.devid, dev.verx10);
            return 1;
        }
        elk_isa_info isa;
        elk_init_isa_info(&isa, &dev);
        elk_op.clear();
        for (int k = 0; k < NUM_ELK_OPCODES; ++k)
            if (const struct elk_opcode_desc* od = elk_opcode_desc(&isa, elk_opcode(k))) elk_op[od->name] = k;
        const eu::Gen& g = *eu::gen_for(dv.ver);
        int ops = 0, refs = 0, before = checks;
        for (int o = 0; o < 255; ++o) {
            const Op op = Op(o);
            if (!g.has(op) || op == Op::kIllegal) continue;
            ++ops;
            const auto it = elk_op.find(eu::op_name(op));
            if (it == elk_op.end()) printf("  %s: elk has no %s\n", g.name, eu::op_name(op));
            else if (elk_opcode_encode(&isa, elk_opcode(it->second)) != g.ops->hw[o])
                printf("FAIL %s %s: opcode number\n", g.name, eu::op_name(op)), ++fails;
            for (int n = 0; n < 4000; ++n) {
                eu::Inst i = rnd_inst(g, op);
                if (g.verx10 < 60) i.acc_wr = false;
                if (g.verx10 < 70) i.flag &= 1; // one flag register
                if (g.verx10 < 80) {            // eight address sub-registers
                    i.dst.addr_subnr &= 7;
                    for (eu::Reg& s : i.src) s.addr_subnr &= 7;
                }
                if (g.verx10 == 45 || g.verx10 == 50) i.mask_ex = coin();
                if (eu::is_send(op)) {
                    if (g.verx10 < 60) i.base_mrf = uint8_t(rnd(16)), i.mask_ex = false;
                    if (!i.desc_reg) i.desc &= g.verx10 >= 50 ? (1u << 29) - 1 : (1u << 24) - 1;
                }
                for (eu::Reg& s : i.src) // DF immediates start with Gfx8
                    if (g.verx10 < 80 && s.is_imm() && s.type == Type::kDF) s.type = Type::kF, s.imm &= 0xffffffff;
                if (op == Op::kDim) i.src[0] = eu::imm_df(rnd(1000) * 0.5), i.src[0].type = Type::kF;
                if (g.fmt(op) == Fmt::kThree) { // dword sub-registers; types appear with Gfx7, half float with Gfx8
                    for (eu::Reg& s : i.src) s.subnr &= ~3;
                    if (g.verx10 < 70) i.dst.file = coin() ? File::kMrf : File::kGrf, i.dst.nr &= 15, i.dst.type = i.src[0].type = i.src[1].type = i.src[2].type = Type::kF;
                    if (g.verx10 < 80) {
                        if (i.dst.type == Type::kHF) i.dst.type = Type::kF;
                        for (eu::Reg& s : i.src)
                            if (s.type == Type::kHF) s.type = Type::kF;
                    }
                }
                if (eu::is_flow(op)) {
                    const int32_t lim = g.verx10 < 80 ? 1 << 15 : 1 << 20, u = op == Op::kJmpi || op == Op::kCall || op == Op::kCalla ? g.jmpi_unit : g.jump_unit;
                    const int32_t step = 16 / u;
                    if (i.jip) i.jip = (int32_t(rnd(2 * lim / step)) - lim / step) * 16;
                    if (i.uip) i.uip = (int32_t(rnd(2 * lim / step)) - lim / step) * 16;
                    if (g.verx10 < 60) i.pop = uint8_t(rnd(4));
                    if (g.verx10 < 80) i.branch_ctrl = false;
                }
                uint64_t ours[2] = {}, ref[2] = {}, again[2] = {};
                const char* err = nullptr;
                ++checks;
                if (!eu::encode(i, ours, &err, g)) {
                    report(g, eu::op_name(op), err ? err : "encode", ours, ref);
                    continue;
                }
                eu::Inst back;
                if (!eu::decode(ours, back, &err, g) || !eu::encode(back, again, &err, g) || memcmp(again, ours, 16))
                    report(g, eu::op_name(op), err ? err : "decode round trip", ours, again);
                if (eu::is_flow(op)) {
                    if (it != elk_op.end() && op != Op::kDo) check_branch(&isa, g, i, ours);
                    continue;
                }
                if (!reference(&isa, g, i, ref)) continue;
                ++refs;
                if (memcmp(ours, ref, 16)) report(g, eu::op_name(op), "differs from elk", ours, ref);
            }
        }
        for (const auto& [name, k] : elk_op) {
            bool have = false;
            for (int o = 0; o < 255; ++o) have |= g.has(Op(o)) && name == eu::op_name(Op(o));
            if (!have) printf("  %s: not in our table: %s\n", g.name, name.c_str());
        }
        printf("%-7s %d opcodes, %d instructions, %d compared bit for bit\n", g.name, ops, checks - before, refs);
        flow_programs(&isa, g);
        if (g.verx10 == 60) gfx6_messages(&isa, g);
        expected(&isa, g, tests + dv.dir);
    }
    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
