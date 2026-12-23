// Host test of the intel-xe Gen12 EU encoder and SWSB pass against Mesa 21.3.9 (emitter, disassembler, validator)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/eu.h"
#include "mesa/brwcheck.h"
#include "ref.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace fb::xe::eu;

static int g_pass, g_fail;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (c) ++g_pass;                                                                                               \
        else {                                                                                                         \
            ++g_fail;                                                                                                  \
            printf("  FAIL line %d: %s\n", __LINE__, #c);                                                              \
        }                                                                                                              \
    } while (0)

static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd() {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return static_cast<uint32_t>(g_rng >> 11);
}
static uint32_t rnd(uint32_t n) { return rnd() % n; }
template <class T, size_t N> static T pick(const T (&a)[N]) { return a[rnd(N)]; }

static std::string disasm(const void* code, size_t bytes) {
    std::vector<char> t(1 << 16);
    brwcheck_disasm(code, bytes, t.data(), t.size());
    return t.data();
}

// ---------------------------------------------------------------------------------------- Mesa reference

static RefReg ref_reg(const Reg& r) {
    RefReg x{};
    x.file = static_cast<uint8_t>(r.file), x.type = static_cast<uint8_t>(r.type), x.nr = r.nr, x.subnr = r.subnr;
    x.vstride = r.vstride, x.width = r.width, x.hstride = r.hstride, x.neg = r.neg, x.abs = r.abs;
    x.indirect = r.indirect, x.addr_subnr = r.addr_subnr, x.addr_imm = r.addr_imm, x.imm = r.imm;
    return x;
}

static RefInst ref_inst(const Inst& i) {
    RefInst x{};
    x.op = static_cast<uint8_t>(i.op), x.exec = i.exec, x.group = i.group, x.cmod = i.cmod, x.pred = i.pred;
    x.pred_inv = i.pred_inv, x.flag = i.flag, x.sat = i.sat, x.nomask = i.nomask, x.acc_wr = i.acc_wr;
    x.swsb_regdist = i.swsb.regdist, x.swsb_sbid = i.swsb.sbid, x.swsb_mode = i.swsb.mode;
    x.sfid = i.sfid, x.eot = i.eot, x.desc = i.desc, x.ex_desc = i.ex_desc;
    x.dst = ref_reg(i.dst);
    for (int s = 0; s < 3; ++s) x.src[s] = ref_reg(i.src[s]);
    return x;
}

// ---------------------------------------------------------------------------------------- random instructions

static const Op k1Src[] = {Op::kMov, Op::kNot, Op::kFrc, Op::kRndd, Op::kRnde, Op::kRndu, Op::kRndz,
                           Op::kLzd, Op::kFbh, Op::kFbl, Op::kCbit, Op::kBfrev};
static const Op k2Src[] = {Op::kSel, Op::kAnd, Op::kOr, Op::kXor, Op::kShr, Op::kShl, Op::kAsr, Op::kRol, Op::kRor,
                           Op::kAdd, Op::kMul, Op::kAvg, Op::kMac, Op::kMach, Op::kAddc, Op::kSubb, Op::kBfi1, Op::kCmp};
static const Op k3Src[] = {Op::kMad, Op::kCsel, Op::kBfe, Op::kBfi2};
static const Type kRegTypes[] = {Type::kUB, Type::kB, Type::kUW, Type::kW, Type::kUD, Type::kD, Type::kHF, Type::kF};

static Swsb rnd_swsb() {
    Swsb s;
    switch (rnd(4)) {
    case 0: break;
    case 1: s.regdist = static_cast<uint8_t>(1 + rnd(7)); break;
    case 2: s.sbid = static_cast<uint8_t>(rnd(16)), s.mode = pick((const uint8_t[]){kSbidSet, kSbidDst, kSbidSrc}); break;
    default:
        s.regdist = static_cast<uint8_t>(1 + rnd(7)), s.sbid = static_cast<uint8_t>(rnd(16));
        s.mode = rnd(2) ? kSbidSet : kSbidDst;
        break;
    }
    return s;
}

static Reg rnd_src(Type t) {
    Reg r = grf(rnd(128), t, rnd(32) / type_size(t) * type_size(t));
    r.vstride = pick((const uint8_t[]){0, 1, 2, 4, 8, 16, 32});
    r.width = pick((const uint8_t[]){1, 2, 4, 8, 16});
    r.hstride = pick((const uint8_t[]){0, 1, 2, 4});
    if (!rnd(8)) r = arf(rnd(2) ? kArfNull : kArfAcc, t), r.vstride = 8, r.width = 8, r.hstride = 1;
    r.neg = rnd(4) == 0, r.abs = rnd(4) == 0;
    return r;
}

static Reg rnd_dst(Type t) {
    Reg r = grf(rnd(128), t, rnd(32) / type_size(t) * type_size(t));
    r.hstride = pick((const uint8_t[]){1, 2, 4});
    if (!rnd(8)) r = null_reg(t), r.hstride = pick((const uint8_t[]){1, 2});
    return r;
}

static Reg rnd_imm(Type t) {
    switch (t) {
    case Type::kW: case Type::kUW: case Type::kHF: {
        Reg r = imm_uw(static_cast<uint16_t>(rnd()));
        r.type = t;
        return r;
    }
    default: {
        Reg r = imm_ud(rnd());
        r.type = t == Type::kUB || t == Type::kB ? Type::kUD : t;
        return r;
    }
    }
}

static Inst rnd_common() {
    Inst i;
    i.exec = pick((const uint8_t[]){1, 2, 4, 8, 16, 32});
    i.group = static_cast<uint8_t>(rnd(8) * 4);
    i.pred = rnd(2) ? 0 : pick((const uint8_t[]){1, 2, 3, 8, 9, 10, 11});
    i.pred_inv = rnd(4) == 0, i.flag = static_cast<uint8_t>(rnd(4));
    i.sat = rnd(4) == 0, i.nomask = rnd(2), i.acc_wr = rnd(8) == 0;
    i.swsb = rnd_swsb();
    return i;
}

static Inst rnd_inst() {
    Inst i = rnd_common();
    const uint32_t kind = rnd(16);
    if (kind < 4) {
        i.op = pick(k1Src);
        const Type t = pick(kRegTypes);
        i.dst = rnd_dst(pick(kRegTypes));
        i.src[0] = i.op == Op::kMov && rnd(3) == 0 ? rnd_imm(t) : rnd_src(t);
        if (i.op == Op::kMov && rnd(6) == 0) { // indirect source
            i.src[0] = grf(0, t), i.src[0].indirect = true, i.src[0].addr_subnr = static_cast<uint8_t>(rnd(16));
            i.src[0].addr_imm = static_cast<int16_t>(rnd(512));
            i.src[0].vstride = 1, i.src[0].width = 1, i.src[0].hstride = 0;
        }
        if (i.op == Op::kMov && rnd(8) == 0) i.src[0] = pick((const Reg[]){imm_v(rnd()), imm_vf(rnd()), imm_uw(7)});
        i.cmod = static_cast<uint8_t>(rnd(2) ? 0 : pick((const uint8_t[]){1, 2, 3, 4, 5, 6, 8, 9}));
    } else if (kind < 10) {
        i.op = pick(k2Src);
        const Type t = pick(kRegTypes);
        i.dst = rnd_dst(pick(kRegTypes));
        i.src[0] = rnd_src(t);
        i.src[0].file = i.src[0].file == File::kArf && i.src[0].nr == kArfAcc ? File::kArf : i.src[0].file;
        i.src[1] = rnd(3) == 0 ? rnd_imm(pick(kRegTypes)) : rnd_src(pick(kRegTypes));
        if (i.src[1].file == File::kArf) i.src[1] = rnd_src(t), i.src[1].file = File::kGrf;
        i.cmod = static_cast<uint8_t>(i.op == Op::kCmp ? pick((const uint8_t[]){1, 2, 3, 4, 5, 6, 8, 9})
                                      : rnd(2)        ? 0
                                                      : pick((const uint8_t[]){1, 2, 3, 4, 5, 6}));
    } else if (kind < 13) {
        i.op = pick(k3Src);
        const bool fl = i.op == Op::kMad && rnd(2);
        const Type kInt[] = {Type::kUB, Type::kB, Type::kUW, Type::kW, Type::kUD, Type::kD};
        auto ty = [&] { return fl ? pick((const Type[]){Type::kF, Type::kHF}) : pick(kInt); };
        i.dst = grf(rnd(128), ty(), rnd(4) * 8), i.dst.hstride = 1;
        for (int s = 0; s < 3; ++s) {
            Reg r = grf(rnd(128), ty(), rnd(32));
            r.subnr = static_cast<uint8_t>(r.subnr / type_size(r.type) * type_size(r.type));
            r.vstride = pick((const uint8_t[]){0, 1, 4, 8}), r.width = 8, r.hstride = pick((const uint8_t[]){0, 1, 2, 4});
            r.neg = rnd(4) == 0, r.abs = rnd(4) == 0;
            i.src[s] = r;
        }
        if (rnd(4) == 0) {
            const int s = rnd(2) ? 0 : 2;
            Reg r = imm_uw(static_cast<uint16_t>(rnd()));
            r.type = fl ? Type::kHF : pick((const Type[]){Type::kW, Type::kUW});
            i.src[s] = r;
        }
        i.cmod = static_cast<uint8_t>(rnd(2) ? 0 : pick((const uint8_t[]){1, 2, 3, 4, 5, 6}));
    } else if (kind < 14) {
        i.op = Op::kMath;
        i.cmod = pick((const uint8_t[]){1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13});
        const Type t = i.cmod >= 11 ? pick((const Type[]){Type::kD, Type::kUD}) : pick((const Type[]){Type::kF, Type::kHF});
        i.dst = grf(rnd(128), t), i.src[0] = rnd_src(t);
        i.src[0].file = File::kGrf;
        i.src[1] = i.cmod == kMathPow || i.cmod == kMathFdiv || i.cmod >= 11 ? rnd_src(t) : null_reg(Type::kF);
        if (i.src[1].file == File::kArf && !i.src[1].is_null()) i.src[1].file = File::kGrf;
        if (i.cmod >= 11) i.src[0].neg = i.src[0].abs = i.src[1].neg = i.src[1].abs = false;
    } else if (kind < 15) {
        i.op = Op::kSend;
        i.pred = 0, i.sat = false, i.acc_wr = false;
        i.sfid = static_cast<uint8_t>(rnd(16)), i.eot = rnd(8) == 0;
        i.dst = rnd(4) ? grf(rnd(128), Type::kUD) : null_reg();
        i.src[0] = grf(rnd(128), Type::kUD);
        i.desc = rnd();
        i.ex_desc = rnd(2) ? rnd() & ~0x3fu : 0;
        i.src[1] = i.ex_desc ? grf(rnd(128), Type::kUD) : null_reg();
    } else {
        i.op = Op::kSync;
        i.cmod = pick((const uint8_t[]){kSyncNop, kSyncAllRd, kSyncAllWr});
        i.pred = 0, i.sat = false, i.acc_wr = false;
    }
    return i;
}

static bool encode_ref(const Inst& i, uint64_t q[2]) {
    ref_begin();
    const RefInst r = ref_inst(i);
    if (!ref_emit(&r)) return false;
    uint8_t buf[64];
    const size_t n = ref_end(buf, sizeof(buf));
    if (n < 16) return false;
    memcpy(q, buf, 16);
    return true;
}

static void test_random_vs_mesa() {
    printf("== encoder vs Mesa brw_eu_emit (random instructions)\n");
    uint32_t same = 0, diff = 0, rejected = 0, shown = 0, kinds[128] = {};
    for (uint32_t it = 0; it < 40000; ++it) {
        const Inst i = rnd_inst();
        uint64_t a[2], b[2];
        const char* err = nullptr;
        if (!encode(i, a, &err)) {
            ++rejected;
            continue;
        }
        if (!encode_ref(i, b)) continue;
        if (a[0] == b[0] && a[1] == b[1]) {
            ++same;
            kinds[static_cast<uint8_t>(i.op) & 127]++;
            continue;
        }
        ++diff;
        if (shown++ < 12) {
            printf("  mismatch op %u: krnl 0x%016" PRIx64 " 0x%016" PRIx64 " mesa 0x%016" PRIx64 " 0x%016" PRIx64 "\n",
                   static_cast<unsigned>(i.op), a[0], a[1], b[0], b[1]);
            printf("    krnl: %s    mesa: %s", disasm(a, 16).c_str(), disasm(b, 16).c_str());
        }
    }
    uint32_t ops = 0;
    for (uint32_t k : kinds) ops += k != 0;
    printf("  %u identical, %u different, %u rejected by the krnl encoder, %u opcodes covered\n", same, diff, rejected,
           ops);
    CHECK(diff == 0);
    CHECK(same > 30000);
    CHECK(ops >= 37);
}

// ---------------------------------------------------------------------------------------- flow control programs

static Inst alu(Op op, Reg d, Reg a, Reg b) {
    Inst i;
    i.op = op, i.dst = d, i.src[0] = a, i.src[1] = b;
    return i;
}
static Inst flow(Op op, uint8_t pred = 0) {
    Inst i;
    i.op = op, i.pred = pred;
    return i;
}

static void gen_block(std::vector<Inst>& p, int depth, int loops) {
    const int n = 1 + static_cast<int>(rnd(4));
    for (int k = 0; k < n; ++k) {
        const uint32_t c = depth < 4 ? rnd(8) : 0;
        if (c == 1) {
            p.push_back(flow(Op::kIf, kPredNormal));
            gen_block(p, depth + 1, loops);
            if (rnd(2)) {
                p.push_back(flow(Op::kElse));
                gen_block(p, depth + 1, loops);
            }
            p.push_back(flow(Op::kEndif));
        } else if (c == 2) {
            p.push_back(flow(Op::kDo));
            gen_block(p, depth + 1, loops + 1);
            p.push_back(flow(Op::kWhile, kPredNormal));
        } else if (c == 3 && loops) {
            p.push_back(flow(rnd(2) ? Op::kBreak : Op::kCont, kPredNormal));
        } else {
            p.push_back(alu(Op::kAdd, grf(1 + rnd(20), Type::kF), grf(1 + rnd(20), Type::kF), grf(1 + rnd(20), Type::kF)));
        }
    }
}

static void test_flow_vs_mesa() {
    printf("== structured flow control vs Mesa (brw_IF/ELSE/ENDIF/DO/WHILE/BREAK/CONT + brw_set_uip_jip)\n");
    uint32_t same = 0, diff = 0, insts = 0;
    for (uint32_t it = 0; it < 2000; ++it) {
        std::vector<Inst> v;
        gen_block(v, 0, 0);
        v.push_back(alu(Op::kMov, grf(30, Type::kF), grf(31, Type::kF), Reg()));
        gpu::Vec<Inst> p;
        ref_begin();
        for (const Inst& i : v) {
            p.push(i);
            const RefInst r = ref_inst(i);
            ref_emit(&r);
        }
        std::vector<uint8_t> ref(v.size() * 16 + 64);
        const size_t rn = ref_end(ref.data(), ref.size());
        gpu::Vec<uint32_t> out;
        const char* e = assemble(p, out);
        insts += static_cast<uint32_t>(v.size());
        if (!e && out.size() * 4 == rn && !memcmp(out.data(), ref.data(), rn)) {
            ++same;
            continue;
        }
        ++diff;
        if (diff <= 3) {
            printf("  mismatch (%s): krnl %zu bytes, mesa %zu bytes\n", e ? e : "-", out.size() * 4, rn);
            const uint8_t* a = reinterpret_cast<const uint8_t*>(out.data());
            for (size_t o = 0; o + 16 <= rn && o + 16 <= out.size() * 4; o += 16)
                if (memcmp(a + o, ref.data() + o, 16)) {
                    printf("    first difference at 0x%zx\n    krnl: %s    mesa: %s", o, disasm(a + o, 16).c_str(),
                           disasm(ref.data() + o, 16).c_str());
                    uint64_t x[2], y[2];
                    memcpy(x, a + o, 16), memcpy(y, ref.data() + o, 16);
                    printf("    krnl 0x%016" PRIx64 " 0x%016" PRIx64 " mesa 0x%016" PRIx64 " 0x%016" PRIx64 "\n", x[0], x[1],
                           y[0], y[1]);
                    if (getenv("EU_TEST_VERBOSE"))
                        printf("--- krnl\n%s--- mesa\n%s", disasm(out.data(), out.size() * 4).c_str(),
                               disasm(ref.data(), rn).c_str());
                    break;
                }
        }
    }
    printf("  %u programs identical, %u different (%u instructions)\n", same, diff, insts);
    CHECK(diff == 0);
}

// ---------------------------------------------------------------------------------------- SWSB: Mesa test cases

static Reg G(uint32_t i) { return grf(20 + i, Type::kD); }
static const Reg X = grf(40, Type::kD), Y = grf(41, Type::kD);

static Inst send(Reg d, Reg desc_reg, Reg payload, uint8_t sfid = 0) {
    // emit_SEND(dst, desc, payload): payload mlen 1; the register descriptor is modelled as a 1-GRF second payload
    Inst i;
    i.op = Op::kSend, i.sfid = sfid, i.dst = d, i.src[0] = payload, i.src[1] = desc_reg;
    i.desc = msg_desc(1, 1, false), i.ex_desc = msg_ex_desc(1);
    return i;
}

static Swsb rd(uint8_t d) {
    Swsb s;
    s.regdist = d;
    return s;
}
static Swsb sb(uint8_t mode, uint8_t id, uint8_t d = 0) {
    Swsb s;
    s.mode = mode, s.sbid = id, s.regdist = d;
    return s;
}

static bool run(std::vector<Inst> v, gpu::Vec<Inst>& p) {
    p.clear();
    for (const Inst& i : v) p.push(i);
    const char* e = lower_scoreboard(p);
    if (e) printf("  lower_scoreboard: %s\n", e);
    return !e;
}

static bool sw_eq(const Swsb& a, const Swsb& b) {
    return a.mode == b.mode && a.regdist == b.regdist && (!a.mode || a.sbid == b.sbid);
}
#define EXPECT_SWSB(p, k, want) CHECK((p).size() > (k) && sw_eq((p)[k].swsb, want))

static void test_mesa_scoreboard_cases() {
    printf("== SWSB: Mesa test_fs_scoreboard.cpp cases\n");
    gpu::Vec<Inst> p;
    // RAW
    CHECK(run({alu(Op::kAdd, X, G(1), G(2)), alu(Op::kMul, Y, G(3), G(4)), alu(Op::kAnd, G(5), X, Y)}, p));
    EXPECT_SWSB(p, 0, Swsb{}); EXPECT_SWSB(p, 1, Swsb{}); EXPECT_SWSB(p, 2, rd(1));
    CHECK(run({alu(Op::kAdd, X, G(1), G(2)), alu(Op::kMul, G(3), G(4), G(5)), send(G(6), G(7), X)}, p));
    EXPECT_SWSB(p, 0, Swsb{}); EXPECT_SWSB(p, 1, Swsb{}); EXPECT_SWSB(p, 2, sb(kSbidSet, 0, 2));
    CHECK(run({send(X, G(1), G(2)), alu(Op::kMul, Y, G(3), G(4)), alu(Op::kAnd, G(5), X, Y)}, p));
    EXPECT_SWSB(p, 0, sb(kSbidSet, 0)); EXPECT_SWSB(p, 1, Swsb{}); EXPECT_SWSB(p, 2, sb(kSbidDst, 0, 1));
    CHECK(run({send(X, G(1), G(2)), send(G(3), X, G(4), 1)}, p));
    EXPECT_SWSB(p, 0, sb(kSbidSet, 0));
    CHECK(p.size() == 3 && p[1].op == Op::kSync); EXPECT_SWSB(p, 1, sb(kSbidDst, 0)); EXPECT_SWSB(p, 2, sb(kSbidSet, 1));
    // WAR
    CHECK(run({alu(Op::kAdd, G(1), X, G(2)), alu(Op::kMul, G(3), G(4), G(5)), alu(Op::kAnd, X, G(6), G(7))}, p));
    EXPECT_SWSB(p, 0, Swsb{}); EXPECT_SWSB(p, 1, Swsb{}); EXPECT_SWSB(p, 2, Swsb{});
    CHECK(run({alu(Op::kAdd, G(1), X, G(2)), alu(Op::kMul, G(3), G(4), G(5)), send(X, G(6), G(7))}, p));
    EXPECT_SWSB(p, 2, sb(kSbidSet, 0, 2));
    CHECK(run({send(G(1), G(2), X), alu(Op::kMul, G(4), G(5), G(6)), alu(Op::kAnd, X, G(7), G(8))}, p));
    EXPECT_SWSB(p, 0, sb(kSbidSet, 0)); EXPECT_SWSB(p, 1, Swsb{}); EXPECT_SWSB(p, 2, sb(kSbidSrc, 0));
    CHECK(run({send(G(1), G(2), X), send(X, G(3), G(4), 1)}, p));
    CHECK(p.size() == 3 && p[1].op == Op::kSync); EXPECT_SWSB(p, 1, sb(kSbidSrc, 0)); EXPECT_SWSB(p, 2, sb(kSbidSet, 1));
    // WAW
    CHECK(run({alu(Op::kAdd, X, G(1), G(2)), alu(Op::kMul, G(3), G(4), G(5)), alu(Op::kAnd, X, G(6), G(7))}, p));
    EXPECT_SWSB(p, 2, rd(2));
    CHECK(run({alu(Op::kAdd, X, G(1), G(2)), alu(Op::kMul, G(3), G(4), G(5)), send(X, G(6), G(7))}, p));
    EXPECT_SWSB(p, 2, sb(kSbidSet, 0, 2));
    CHECK(run({send(X, G(1), G(2)), alu(Op::kMul, G(3), G(4), G(5)), alu(Op::kAnd, X, G(6), G(7))}, p));
    EXPECT_SWSB(p, 0, sb(kSbidSet, 0)); EXPECT_SWSB(p, 2, sb(kSbidDst, 0));
    CHECK(run({send(X, G(1), G(2)), send(X, G(3), G(4), 1)}, p));
    CHECK(p.size() == 3 && p[1].op == Op::kSync); EXPECT_SWSB(p, 1, sb(kSbidDst, 0)); EXPECT_SWSB(p, 2, sb(kSbidSet, 1));

    auto xr = [](uint32_t d) { return alu(Op::kXor, G(d), G(1), G(2)); };
    const Inst xx = alu(Op::kXor, X, G(1), G(2)), add = alu(Op::kAdd, X, G(1), G(2)), mul = alu(Op::kMul, X, G(1), G(2));
    const Inst rol = alu(Op::kRol, X, G(1), G(2));
    const Inst DO = flow(Op::kDo), WH = flow(Op::kWhile, kPredNormal), IF = flow(Op::kIf), EL = flow(Op::kElse),
               EN = flow(Op::kEndif);
    // loops: indices after lowering equal the input indices (no SYNC needed)
    CHECK(run({xx, DO, add, WH, mul}, p));
    EXPECT_SWSB(p, 2, rd(1)); EXPECT_SWSB(p, 4, rd(1));
    CHECK(run({xx, xr(3), xr(4), xr(5), DO, add, WH, mul}, p));
    EXPECT_SWSB(p, 5, rd(2)); EXPECT_SWSB(p, 7, rd(2));
    CHECK(run({xx, DO, xr(3), xr(4), xr(5), xr(6), add, WH, mul}, p));
    EXPECT_SWSB(p, 6, rd(5)); EXPECT_SWSB(p, 8, rd(1));
    // conditionals
    CHECK(run({xx, IF, add, EN, mul}, p));
    EXPECT_SWSB(p, 2, rd(2)); EXPECT_SWSB(p, 4, rd(2));
    CHECK(run({xx, xr(3), xr(4), xr(5), IF, add, EN, mul}, p));
    EXPECT_SWSB(p, 5, rd(5)); EXPECT_SWSB(p, 7, rd(2));
    CHECK(run({xx, IF, xr(3), xr(4), xr(5), add, EN, mul}, p));
    EXPECT_SWSB(p, 5, rd(5)); EXPECT_SWSB(p, 7, rd(2));
    CHECK(run({xx, IF, add, xr(3), xr(4), xr(5), EN, mul}, p));
    EXPECT_SWSB(p, 2, rd(2)); EXPECT_SWSB(p, 7, rd(3));
    CHECK(run({xx, IF, add, EL, rol, EN, mul}, p));
    EXPECT_SWSB(p, 2, rd(2)); EXPECT_SWSB(p, 4, rd(2)); EXPECT_SWSB(p, 6, rd(2));
    CHECK(run({xx, IF, xr(3), xr(4), xr(5), add, EL, xr(6), xr(7), xr(8), xr(9), rol, EN, mul}, p));
    EXPECT_SWSB(p, 5, rd(5)); EXPECT_SWSB(p, 11, rd(6)); EXPECT_SWSB(p, 13, rd(2));
    CHECK(run({xx, IF, add, xr(3), xr(4), xr(5), EL, rol, xr(6), xr(7), xr(8), xr(9), EN, mul}, p));
    EXPECT_SWSB(p, 2, rd(2)); EXPECT_SWSB(p, 7, rd(2)); EXPECT_SWSB(p, 13, rd(6));
    CHECK(run({xx, xr(3), xr(4), xr(5), xr(6), xr(7), IF, add, EL, rol, EN, mul}, p));
    EXPECT_SWSB(p, 7, rd(7)); EXPECT_SWSB(p, 9, rd(2)); EXPECT_SWSB(p, 11, rd(2));
}

// ---------------------------------------------------------------------------------------- SWSB: hazard model

#include "hazard.h"

static void test_hazards() {
    printf("== SWSB: random straight-line programs against an independent hazard model\n");
    uint32_t ok = 0, bad = 0, syncs = 0, insts = 0;
    for (uint32_t it = 0; it < 3000; ++it) {
        gpu::Vec<Inst> p;
        const uint32_t n = 20 + rnd(120);
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t c = rnd(10);
            Inst i;
            if (c < 6) {
                i = alu(pick((const Op[]){Op::kAdd, Op::kMul, Op::kAnd, Op::kXor}), grf(1 + rnd(12), Type::kD),
                        grf(1 + rnd(12), Type::kD), grf(1 + rnd(12), Type::kD));
                if (rnd(4) == 0) i.exec = 16; // two registers
            } else if (c < 8) {
                i.op = Op::kMath, i.cmod = kMathInv, i.dst = grf(1 + rnd(12), Type::kF);
                i.src[0] = grf(1 + rnd(12), Type::kF), i.src[1] = null_reg(Type::kF);
            } else {
                const uint32_t ml = 1 + rnd(2), rl = rnd(3);
                i.op = Op::kSend, i.sfid = kSfidSampler, i.desc = msg_desc(ml, rl, false);
                i.dst = rl ? grf(1 + rnd(11), Type::kUD) : null_reg();
                i.src[0] = grf(1 + rnd(11), Type::kUD), i.src[1] = null_reg();
            }
            p.push(i);
        }
        if (lower_scoreboard(p)) {
            ++bad;
            continue;
        }
        insts += static_cast<uint32_t>(p.size());
        for (const Inst& i : p) syncs += i.op == Op::kSync;
        std::string why;
        if (hazard_check(p, why)) {
            ++ok;
        } else if (++bad <= 3) {
            printf("  hazard: %s\n", why.c_str());
            if (getenv("EU_TEST_VERBOSE") && bad == 1) {
                const size_t at = static_cast<size_t>(atoi(why.substr(why.rfind(' ') + 1).c_str()));
                gpu::Vec<Inst> win;
                for (size_t k = at > 24 ? at - 24 : 0; k <= at; ++k) win.push(p[k]);
                for (Inst& x : win)
                    if (is_flow(x.op)) x.op = Op::kNop;
                for (const Inst& x : win) {
                    uint64_t q[2];
                    if (encode(x, q, nullptr)) printf("    %s", disasm(q, 16).c_str());
                }
            }
        }
    }
    printf("  %u programs clean, %u with uncovered hazards (%u instructions, %u SYNC inserted)\n", ok, bad, insts, syncs);
    CHECK(bad == 0);
}

// ---------------------------------------------------------------------------------------- encode + validate

static void test_validate_program() {
    printf("== annotated program: assemble, Mesa disassembly and validation\n");
    gpu::Vec<Inst> p;
    auto push = [&](Inst i) { p.push(i); };
    push(alu(Op::kMov, grf(10, Type::kF), imm_f(1.5f), Reg()));
    push(alu(Op::kAdd, grf(11, Type::kF), grf(10, Type::kF), grf(2, Type::kF)));
    Inst m;
    m.op = Op::kMath, m.cmod = kMathInv, m.dst = grf(12, Type::kF), m.src[0] = grf(11, Type::kF), m.src[1] = null_reg(Type::kF);
    push(m);
    Inst c = alu(Op::kCmp, null_reg(Type::kF), grf(12, Type::kF), imm_f(0.5f));
    c.cmod = kCmGe;
    push(c);
    push(flow(Op::kIf, kPredNormal));
    push(alu(Op::kMul, grf(13, Type::kF), grf(12, Type::kF), grf(11, Type::kF)));
    push(flow(Op::kElse));
    Inst mad;
    mad.op = Op::kMad, mad.dst = grf(13, Type::kF), mad.src[0] = grf(10, Type::kF), mad.src[1] = grf(11, Type::kF);
    mad.src[2] = grf(12, Type::kF);
    push(mad);
    push(flow(Op::kEndif));
    Inst s;
    s.op = Op::kSend, s.sfid = kSfidThreadSpawner, s.eot = true, s.nomask = true, s.desc = msg_desc(1, 0, false);
    s.dst = null_reg(), s.src[0] = grf(127, Type::kUD), s.src[1] = null_reg();
    push(alu(Op::kMov, grf(127, Type::kUD), grf(0, Type::kUD), Reg()));
    p.back().nomask = true;
    push(s);
    CHECK(!lower_scoreboard(p));
    gpu::Vec<uint32_t> out;
    const char* e = assemble(p, out);
    CHECK(!e);
    std::vector<char> err(1 << 16);
    const int valid = brwcheck_validate(out.data(), out.size() * 4, err.data(), err.size());
    CHECK(valid == 1);
    const std::string text = disasm(out.data(), out.size() * 4);
    if (getenv("EU_TEST_VERBOSE") || valid != 1) printf("%s%s", text.c_str(), valid ? "" : err.data());
    CHECK(text.find("math inv(8)") != std::string::npos && text.find("$0") != std::string::npos);
    CHECK(text.find("JIP:") != std::string::npos);
}

int main() {
    if (brwcheck_init(0x4905)) {
        printf("brwcheck_init failed\n");
        return 1;
    }
    test_random_vs_mesa();
    test_flow_vs_mesa();
    test_mesa_scoreboard_cases();
    test_hazards();
    test_validate_program();
    printf("intel-xe EU test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
