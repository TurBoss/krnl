// Host test of the V3D 4.2 / 7.1 QPU encoder, decoder and disassembler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/qpu.h"

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace fb::v3d::qpu;

namespace {

int failures = 0;

#define EXPECT(c, ...)                                                            \
    do {                                                                          \
        if (!(c)) {                                                               \
            if (++failures <= 40) {                                               \
                std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);          \
                std::printf(__VA_ARGS__);                                         \
                std::printf("\n");                                                \
            }                                                                     \
        }                                                                         \
    } while (0)

constexpr uint32_t kVers[2] = {kVer42, kVer71};

std::string dis(uint32_t ver, const Instr& in) {
    char b[160];
    const size_t n = disasm(ver, in, b, sizeof(b));
    return std::string(b, n < sizeof(b) ? n : sizeof(b) - 1);
}

std::string dis(uint32_t ver, uint64_t w) {
    char b[160];
    const size_t n = disasm(ver, w, b, sizeof(b));
    return std::string(b, n < sizeof(b) ? n : sizeof(b) - 1);
}

bool same_input(uint32_t ver, const Instr& x, const Instr& y, const Input& a, const Input& b) {
    if (a.unpack != b.unpack) return false;
    if (ver == kVer71) return a.raddr == b.raddr;
    if (a.mux != b.mux) return false;
    if (a.mux == Mux::kA) return x.raddr_a == y.raddr_a;
    if (a.mux == Mux::kB) return x.raddr_b == y.raddr_b && (x.sig & sig::kSmimmB) == (y.sig & sig::kSmimmB);
    return true;
}

template <class Op>
bool same_alu(uint32_t ver, const Instr& x, const Instr& y, const Alu<Op>& a, const Alu<Op>& b) {
    if (a.op != b.op || a.cond != b.cond || a.pf != b.pf || a.uf != b.uf) return false;
    if (has_dst(a.op) && (a.waddr != b.waddr || a.magic != b.magic || a.pack != b.pack)) return false;
    const int n = num_src(a.op);
    if (n >= 1 && !same_input(ver, x, y, a.a, b.a)) return false;
    return n < 2 || same_input(ver, x, y, a.b, b.b);
}

// Equality of everything an instruction means; operand order of the commutative fadd/fmin pairs
// may be canonicalized by the encoder
bool same(uint32_t ver, const Instr& x, const Instr& y) {
    if (x.is_branch != y.is_branch) return false;
    if (x.is_branch) {
        const Branch &a = x.br, &b = y.br;
        return a.cond == b.cond && a.msfign == b.msfign && a.bdi == b.bdi && a.ub == b.ub &&
               (!a.ub || a.bdu == b.bdu) && a.raddr_a == b.raddr_a && a.offset == b.offset;
    }
    const uint32_t smimm_ab = sig::kSmimmA | sig::kSmimmB;
    if ((x.sig & ~smimm_ab) != (y.sig & ~smimm_ab)) return false;
    if ((x.sig & sig::kWritesAddr) && (x.sig_addr != y.sig_addr || x.sig_magic != y.sig_magic)) return false;
    if (!same_alu(ver, x, y, x.mul, y.mul)) return false;
    if (same_alu(ver, x, y, x.add, y.add) && (x.sig & smimm_ab) == (y.sig & smimm_ab)) return true;
    const AddOp op = x.add.op;
    if (op != AddOp::kFadd && op != AddOp::kFaddnf && op != AddOp::kFmin && op != AddOp::kFmax) return false;
    Instr s = y;
    std::swap(s.add.a, s.add.b);
    if (ver == kVer71) {
        const uint32_t a = y.sig & sig::kSmimmA, b = y.sig & sig::kSmimmB;
        s.sig = (y.sig & ~smimm_ab) | (a ? sig::kSmimmB : 0) | (b ? sig::kSmimmA : 0);
    }
    return same_alu(ver, x, s, x.add, s.add) && (x.sig & smimm_ab) == (s.sig & smimm_ab);
}

// Encodes, decodes and re-encodes; returns false when the encoder rejects
bool roundtrip(uint32_t ver, const Instr& in, uint64_t* out = nullptr) {
    uint64_t w = 0, w2 = 0;
    if (!encode(ver, in, w)) return false;
    Instr d;
    EXPECT(decode(ver, w, d), "v%u decode of own word %016llx (%s)", ver, (unsigned long long)w, dis(ver, in).c_str());
    EXPECT(same(ver, in, d), "v%u %016llx: '%s' decoded as '%s'", ver, (unsigned long long)w,
           dis(ver, in).c_str(), dis(ver, d).c_str());
    EXPECT(encode(ver, d, w2) && w2 == w, "v%u re-encode %016llx -> %016llx", ver, (unsigned long long)w,
           (unsigned long long)w2);
    if (out) *out = w;
    return true;
}

bool is_v71_add(AddOp op) { return op >= AddOp::kVfadd; }
bool is_v71_mul(MulOp op) { return op >= MulOp::kV8dot; }

constexpr Unpack kAllUnpack[] = {Unpack::kNone, Unpack::kAbs, Unpack::kL, Unpack::kH, Unpack::kSat,
                                 Unpack::kNsat, Unpack::kMax0, Unpack::kFF, Unpack::kLL, Unpack::kHH,
                                 Unpack::kSwap, Unpack::kUL, Unpack::kUH, Unpack::kIL, Unpack::kIH};
constexpr Pack kAllPack[] = {Pack::kNone, Pack::kL, Pack::kH};

// Representative operand sets: register file ports, accumulators, small immediates
void set_operands(uint32_t ver, Instr& in, int variant, bool mul) {
    Input& a = mul ? in.mul.a : in.add.a;
    Input& b = mul ? in.mul.b : in.add.b;
    if (ver == kVer42) {
        constexpr Mux sets[5][2] = {{Mux::kA, Mux::kB}, {Mux::kR1, Mux::kR5}, {Mux::kB, Mux::kA},
                                    {Mux::kA, Mux::kA}, {Mux::kR4, Mux::kB}};
        a.mux = sets[variant][0], b.mux = sets[variant][1];
        in.raddr_a = 7, in.raddr_b = variant == 4 ? 33 : 12;
        if (variant == 4) in.sig |= sig::kSmimmB;
        return;
    }
    constexpr uint8_t sets[5][2] = {{7, 12}, {12, 7}, {0, 63}, {5, 5}, {40, 9}};
    a.raddr = sets[variant][0], b.raddr = sets[variant][1];
    if (variant == 4) in.sig |= mul ? sig::kSmimmC : sig::kSmimmA;
}

void test_add_ops() {
    for (uint32_t ver : kVers) {
        size_t total = 0;
        for (uint32_t o = 0; o < uint32_t(AddOp::kCount); ++o) {
            const AddOp op = AddOp(o);
            size_t ok = 0;
            for (int v = 0; v < 5; ++v)
                for (Pack p : kAllPack)
                    for (Unpack ua : kAllUnpack)
                        for (Unpack ub : kAllUnpack) {
                            Instr in;
                            in.add.op = op;
                            in.add.waddr = 17, in.add.magic = false;
                            set_operands(ver, in, v, false);
                            in.add.pack = p, in.add.a.unpack = ua, in.add.b.unpack = ub;
                            ok += roundtrip(ver, in);
                        }
            const bool avail = ver == kVer71 ? op != AddOp::kVpmsetup : !is_v71_add(op);
            EXPECT((ok > 0) == avail, "v%u add op %s: %zu encodings, expected %s", ver, name(op), ok,
                   avail ? "some" : "none");
            total += ok;
        }
        std::printf("v%u add ops: %zu variants round-tripped\n", ver, total);
    }
}

void test_mul_ops() {
    for (uint32_t ver : kVers) {
        size_t total = 0;
        for (uint32_t o = 0; o < uint32_t(MulOp::kCount); ++o) {
            const MulOp op = MulOp(o);
            size_t ok = 0;
            for (int v = 0; v < 5; ++v)
                for (Pack p : kAllPack)
                    for (Unpack ua : kAllUnpack)
                        for (Unpack ub : kAllUnpack) {
                            Instr in;
                            in.mul.op = op;
                            in.mul.waddr = waddr::kTlb;
                            set_operands(ver, in, v, true);
                            in.mul.pack = p, in.mul.a.unpack = ua, in.mul.b.unpack = ub;
                            ok += roundtrip(ver, in);
                        }
            const bool avail = ver == kVer71 || !is_v71_mul(op);
            EXPECT((ok > 0) == avail, "v%u mul op %s: %zu encodings", ver, name(op), ok);
            total += ok;
        }
        std::printf("v%u mul ops: %zu variants round-tripped\n", ver, total);
    }
}

void test_signals() {
    for (uint32_t ver : kVers) {
        int codes = 0;
        for (uint32_t code = 0; code < 32; ++code) {
            Instr d;
            const uint64_t w = 0x3c003186bb800000ull | uint64_t(code) << 53;  // 4.2 nop ; nop
            const uint64_t w71 = 0x38003186bb03f000ull | uint64_t(code) << 53;  // 7.1 add-op nop ; mul nop
            if (!decode(ver, ver == kVer42 ? w : w71, d)) continue;
            ++codes;
            // Rebuild with an op that reads each operand so every small immediate is legal
            Instr in;
            in.sig = d.sig;
            in.add.op = AddOp::kAdd, in.add.waddr = 1, in.add.magic = false;
            in.mul.op = MulOp::kAdd, in.mul.waddr = 2, in.mul.magic = false;
            if (ver == kVer42) in.add.a.mux = Mux::kB, in.raddr_b = 3;
            if (in.sig & sig::kWritesAddr) in.sig_addr = 9;
            uint64_t e;
            EXPECT(roundtrip(ver, in, &e), "v%u signal code %u not encodable: %s", ver, code, dis(ver, in).c_str());
            EXPECT(((e >> 53) & 31) == code, "v%u signal code %u encoded as %u", ver, code, unsigned((e >> 53) & 31));
        }
        EXPECT(codes == (ver == kVer42 ? 27 : 29), "v%u: %d signal codes", ver, codes);
        // Combinations no code expresses
        Instr in;
        in.sig = sig::kThrsw | sig::kLdtlb;
        EXPECT(!roundtrip(ver, in), "v%u thrsw+ldtlb accepted", ver);
        in.sig = ver == kVer42 ? sig::kSmimmA : sig::kRotate;
        EXPECT(!roundtrip(ver, in), "v%u version-foreign signal accepted", ver);
    }
    // 7.1 small immediate on an unused operand and two immediates
    Instr in;
    in.add.op = AddOp::kNot, in.add.waddr = 1, in.add.magic = false;
    in.sig = sig::kSmimmB;
    EXPECT(!roundtrip(kVer71, in), "small immediate on unread operand accepted");
    Instr two;
    two.add.op = AddOp::kAdd, two.mul.op = MulOp::kAdd;
    EXPECT(set_src(kVer71, two, Operand::kAddA, imm(1)), "first immediate");
    EXPECT(!set_src(kVer71, two, Operand::kMulB, imm(2)), "second immediate accepted");
}

void test_flags() {
    for (uint32_t ver : kVers) {
        int ok = 0;
        for (int ac = 0; ac < 5; ++ac)
            for (int mc = 0; mc < 5; ++mc)
                for (int apf = 0; apf < 4; ++apf)
                    for (int mpf = 0; mpf < 4; ++mpf)
                        for (int auf = 0; auf < 13; ++auf)
                            for (int muf = 0; muf < 13; ++muf) {
                                Instr in;
                                in.add.op = AddOp::kFadd, in.add.waddr = 3, in.add.magic = false;
                                in.mul.op = MulOp::kFmul, in.mul.waddr = 4, in.mul.magic = false;
                                in.add.cond = Cond(ac), in.mul.cond = Cond(mc);
                                in.add.pf = PushFlag(apf), in.mul.pf = PushFlag(mpf);
                                in.add.uf = auf ? UpdateFlag(auf + 3) : UpdateFlag::kNone;
                                in.mul.uf = muf ? UpdateFlag(muf + 3) : UpdateFlag::kNone;
                                ok += roundtrip(ver, in);
                            }
        // 1 + 3 apf + 12 auf + 3 mpf + 12 muf + 16 ac/mpf + 16 mc/apf + 16 mc/ac + 48 mc/auf
        EXPECT(ok == 127, "v%u: %d flag combinations encodable, expected 127", ver, ok);
        Instr in;
        in.add.op = AddOp::kAdd, in.add.waddr = 1, in.add.magic = false;
        in.add.pf = PushFlag::kPushZ;
        in.sig = sig::kLdvary, in.sig_addr = 5;
        EXPECT(!roundtrip(ver, in), "v%u flags with ldvary accepted", ver);
    }
}

void test_small_imm() {
    for (uint8_t i = 0; i < 48; ++i) {
        uint8_t j = 99;
        EXPECT(small_imm_index(small_imm_value(i), j) && j == i, "index %u", i);
    }
    EXPECT(small_imm_value(15) == 15 && small_imm_value(16) == uint32_t(-16) && small_imm_value(31) == uint32_t(-1),
           "integers");
    EXPECT(small_imm_value(32) == 0x3b800000 && small_imm_value(40) == 0x3f800000 && small_imm_value(47) == 0x43000000,
           "floats");
    uint8_t j;
    EXPECT(!small_imm_index(0x40400000, j), "3.0 is no small immediate");
}

void test_branches() {
    constexpr int32_t offsets[] = {0, 8, -8, -32, 0x7ffff8, -0x800000, 0x12345670, int32_t(0x80000000), 0x7ffffff8};
    for (uint32_t ver : kVers) {
        int ok = 0;
        for (int c = 0; c < 7; ++c)
            for (int m = 0; m < 3; ++m)
                for (int bdi = 0; bdi < 4; ++bdi)
                    for (int ub = 0; ub < 2; ++ub)
                        for (int bdu = 0; bdu < 4; ++bdu)
                            for (int32_t off : offsets) {
                                Instr in;
                                in.is_branch = true;
                                in.br.cond = BranchCond(c), in.br.msfign = Msfign(m);
                                in.br.bdi = BranchDest(bdi), in.br.ub = ub, in.br.bdu = BranchDest(bdu);
                                in.br.raddr_a = uint8_t(bdi * 13 + bdu), in.br.offset = off;
                                ok += roundtrip(ver, in);
                            }
        EXPECT(ok == 7 * 3 * 4 * 2 * 4 * 9, "v%u: %d branches", ver, ok);
        Instr in;
        in.is_branch = true, in.br.offset = 4;
        EXPECT(!roundtrip(ver, in), "unaligned branch offset accepted");
    }
}

void test_set_src() {
    Instr in;
    in.add.op = AddOp::kFadd, in.mul.op = MulOp::kFmul;
    EXPECT(set_src(kVer42, in, Operand::kAddA, rf(10)) && in.add.a.mux == Mux::kA && in.raddr_a == 10, "A port");
    EXPECT(set_src(kVer42, in, Operand::kAddB, rf(11)) && in.add.b.mux == Mux::kB && in.raddr_b == 11, "B port");
    EXPECT(set_src(kVer42, in, Operand::kMulA, rf(11)) && in.mul.a.mux == Mux::kB, "reuse B");
    EXPECT(!set_src(kVer42, in, Operand::kMulB, rf(12)), "third register accepted");
    EXPECT(!set_src(kVer42, in, Operand::kMulB, imm(3)), "immediate over a used B port");
    EXPECT(set_src(kVer42, in, Operand::kMulB, acc(4)) && in.mul.b.mux == Mux::kR4, "accumulator");
    EXPECT(!set_src(kVer71, in, Operand::kMulB, acc(4)), "accumulator on 7.1");
    Instr k;
    k.add.op = AddOp::kAdd, k.mul.op = MulOp::kAdd;
    EXPECT(set_src(kVer42, k, Operand::kAddB, imm(31)) && (k.sig & sig::kSmimmB) && k.raddr_b == 31, "imm");
    EXPECT(set_src(kVer42, k, Operand::kMulA, imm(31)), "same immediate twice");
    EXPECT(!set_src(kVer42, k, Operand::kMulB, imm(30)), "two immediates on 4.2");
    EXPECT(set_src(kVer42, k, Operand::kAddA, rf(2)) && set_src(kVer42, k, Operand::kMulB, rf(2)), "rf beside imm");
    EXPECT(roundtrip(kVer42, k), "set_src result encodes");
}

// Words with their meaning; texts cross-checked with Mesa's v3d_qpu_disasm (tmp/qpu-mesa)
struct Known {
    uint32_t ver;
    uint64_t word;
    const char* text;
};

const Known kKnown[] = {
    // Own words (--gen-known), texts checked against Mesa's disassembler
    {42, 0x3c00218a0583e1ccull, "fadd rf10, rf7, rf12          ; nop"},
    {42, 0x3c00218a1583e1ccull, "fadd rf10.l, rf7, rf12        ; nop"},
    {42, 0x3c00218a2583e1ccull, "fadd rf10.h, rf7, rf12        ; nop"},
    {42, 0x3c00218a0083e1ccull, "fadd rf10, rf7.abs, rf12.abs  ; nop"},
    {42, 0x3c00218a1083e1ccull, "fadd rf10.l, rf7.abs, rf12.abs; nop"},
    {42, 0x3c00218a2083e1ccull, "fadd rf10.h, rf7.abs, rf12.abs; nop"},
    {42, 0x3c00218a0a83e1ccull, "fadd rf10, rf7.l, rf12.l      ; nop"},
    {42, 0x3c00218a1a83e1ccull, "fadd rf10.l, rf7.l, rf12.l    ; nop"},
    {42, 0x3c00218a2a83e1ccull, "fadd rf10.h, rf7.l, rf12.l    ; nop"},
    {42, 0x3c00218a0f83e1ccull, "fadd rf10, rf7.h, rf12.h      ; nop"},
    {42, 0x3c00218a1f83e1ccull, "fadd rf10.l, rf7.h, rf12.h    ; nop"},
    {42, 0x3c00218a2f83e1ccull, "fadd rf10.h, rf7.h, rf12.h    ; nop"},
    {42, 0x3c00218b0580d1ccull, "faddnf rf11, r5, r1           ; nop"},
    {42, 0x3c00218b1580d1ccull, "faddnf rf11.l, r5, r1         ; nop"},
    {42, 0x3c00218b2580d1ccull, "faddnf rf11.h, r5, r1         ; nop"},
    {42, 0x3c00218b0480d1ccull, "faddnf rf11, r5, r1.abs       ; nop"},
    {42, 0x3c00218b1480d1ccull, "faddnf rf11.l, r5, r1.abs     ; nop"},
    {42, 0x3c00218b2480d1ccull, "faddnf rf11.h, r5, r1.abs     ; nop"},
    {42, 0x3c00218b098291ccull, "faddnf rf11, r1.l, r5         ; nop"},
    {42, 0x3c00218b198291ccull, "faddnf rf11.l, r1.l, r5       ; nop"},
    {42, 0x3c00218b298291ccull, "faddnf rf11.h, r1.l, r5       ; nop"},
    {42, 0x3c00218b0d8291ccull, "faddnf rf11, r1.h, r5         ; nop"},
    {42, 0x3c00218b1d8291ccull, "faddnf rf11.l, r1.h, r5       ; nop"},
    {42, 0x3c00218b2d8291ccull, "faddnf rf11.h, r1.h, r5       ; nop"},
    {42, 0x3c00218c358371ccull, "vfpack rf12, rf12, rf7        ; nop"},
    {42, 0x3c00218c398371ccull, "vfpack rf12, rf12.l, rf7      ; nop"},
    {42, 0x3c00218c3d8371ccull, "vfpack rf12, rf12.h, rf7      ; nop"},
    {42, 0x3c00218d388361ccull, "add rf13, rf7, rf7            ; nop"},
    {42, 0x3c00218e3c83e1ccull, "sub rf14, rf7, rf12           ; nop"},
    {42, 0x3c00218f458291ccull, "fsub rf15, r1, r5             ; nop"},
    {42, 0x3c00218f558291ccull, "fsub rf15.l, r1, r5           ; nop"},
    {42, 0x3c00218f658291ccull, "fsub rf15.h, r1, r5           ; nop"},
    {42, 0x3c00218f418291ccull, "fsub rf15, r1.abs, r5         ; nop"},
    {42, 0x3c00218f518291ccull, "fsub rf15.l, r1.abs, r5       ; nop"},
    {42, 0x3c00218f618291ccull, "fsub rf15.h, r1.abs, r5       ; nop"},
    {42, 0x3c00218f498291ccull, "fsub rf15, r1.l, r5           ; nop"},
    {42, 0x3c00218f598291ccull, "fsub rf15.l, r1.l, r5         ; nop"},
    {42, 0x3c00218f698291ccull, "fsub rf15.h, r1.l, r5         ; nop"},
    {42, 0x3c00218f4d8291ccull, "fsub rf15, r1.h, r5           ; nop"},
    {42, 0x3c00218f5d8291ccull, "fsub rf15.l, r1.h, r5         ; nop"},
    {42, 0x3c00218f6d8291ccull, "fsub rf15.h, r1.h, r5         ; nop"},
    {42, 0x3c002190788371ccull, "min rf16, rf12, rf7           ; nop"},
    {42, 0x3c002191798361ccull, "max rf17, rf7, rf7            ; nop"},
    {42, 0x3c0021927a83e1ccull, "umin rf18, rf7, rf12          ; nop"},
    {42, 0x3c0021937b8291ccull, "umax rf19, r1, r5             ; nop"},
    {42, 0x3c0021947c8371ccull, "shl rf20, rf12, rf7           ; nop"},
    {42, 0x3c0021957d8361ccull, "shr rf21, rf7, rf7            ; nop"},
    {42, 0x3c0021967e83e1ccull, "asr rf22, rf7, rf12           ; nop"},
    {42, 0x3c0021977f8291ccull, "ror rf23, r1, r5              ; nop"},
    {42, 0x3c0021988583e1ccull, "fmin rf24, rf7, rf12          ; nop"},
    {42, 0x3c0021989583e1ccull, "fmin rf24.l, rf7, rf12        ; nop"},
    {42, 0x3c002198a583e1ccull, "fmin rf24.h, rf7, rf12        ; nop"},
    {42, 0x3c002198818371ccull, "fmin rf24, rf12.abs, rf7      ; nop"},
    {42, 0x3c002198918371ccull, "fmin rf24.l, rf12.abs, rf7    ; nop"},
    {42, 0x3c002198a18371ccull, "fmin rf24.h, rf12.abs, rf7    ; nop"},
    {42, 0x3c0021988683e1ccull, "fmin rf24, rf7, rf12.l        ; nop"},
    {42, 0x3c0021989683e1ccull, "fmin rf24.l, rf7, rf12.l      ; nop"},
    {42, 0x3c002198a683e1ccull, "fmin rf24.h, rf7, rf12.l      ; nop"},
    {42, 0x3c0021988783e1ccull, "fmin rf24, rf7, rf12.h        ; nop"},
    {42, 0x3c0021989783e1ccull, "fmin rf24.l, rf7, rf12.h      ; nop"},
    {42, 0x3c002198a783e1ccull, "fmin rf24.h, rf7, rf12.h      ; nop"},
    {42, 0x3c00219ab083e1ccull, "vfmin rf26, rf7, rf12         ; nop"},
    {42, 0x3c00219ab183e1ccull, "vfmin rf26, rf7.ff, rf12      ; nop"},
    {42, 0x3c00219ab283e1ccull, "vfmin rf26, rf7.ll, rf12      ; nop"},
    {42, 0x3c00219ab383e1ccull, "vfmin rf26, rf7.hh, rf12      ; nop"},
    {42, 0x3c00219ab483e1ccull, "vfmin rf26, rf7.swp, rf12     ; nop"},
    {42, 0x3c00219bb58291ccull, "and rf27, r1, r5              ; nop"},
    {42, 0x3c00219cb68371ccull, "or rf28, rf12, rf7            ; nop"},
    {42, 0x3c00219db78361ccull, "xor rf29, rf7, rf7            ; nop"},
    {42, 0x3c00219eb883e1ccull, "vadd rf30, rf7, rf12          ; nop"},
    {42, 0x3c00219fb98291ccull, "vsub rf31, r1, r5             ; nop"},
    {42, 0x3c0021a0ba8071ccull, "not rf32, rf12                ; nop"},
    {42, 0x3c0021a1ba80e1ccull, "neg rf33, rf7                 ; nop"},
    {42, 0x3c0021a2ba8161ccull, "flapush rf34, rf7             ; nop"},
    {42, 0x3c0021a3ba8191ccull, "flbpush rf35, r1              ; nop"},
    {42, 0x3c0021a4ba8271ccull, "flpop rf36, rf12              ; nop"},
    {42, 0x3c0021a5ba82e1ccull, "recip rf37, rf7               ; nop"},
    {42, 0x3c0021a6ba8361ccull, "setmsf rf38, rf7              ; nop"},
    {42, 0x3c0021a7ba8391ccull, "setrevf rf39, r1              ; nop"},
    {42, 0x3c0021a8bb8001ccull, "nop                           ; nop"},
    {42, 0x3c0021a9bb8011ccull, "tidx rf41                     ; nop"},
    {42, 0x3c0021aabb8021ccull, "eidx rf42                     ; nop"},
    {42, 0x3c0021abbb8031ccull, "lr rf43                       ; nop"},
    {42, 0x3c0021acbb8041ccull, "vfla rf44                     ; nop"},
    {42, 0x3c0021adbb8051ccull, "vflna rf45                    ; nop"},
    {42, 0x3c0021aebb8061ccull, "vflb rf46                     ; nop"},
    {42, 0x3c0021afbb8071ccull, "vflnb rf47                    ; nop"},
    {42, 0x3c0021b0bb8081ccull, "fxcd rf48                     ; nop"},
    {42, 0x3c0021b1bb80b1ccull, "xcd rf49                      ; nop"},
    {42, 0x3c00218abb80c1ccull, "fycd rf10                     ; nop"},
    {42, 0x3c00218bbb80f1ccull, "ycd rf11                      ; nop"},
    {42, 0x3c00218cbb8101ccull, "msf rf12                      ; nop"},
    {42, 0x3c00218dbb8111ccull, "revf rf13                     ; nop"},
    {42, 0x3c00218ebb8121ccull, "iid rf14                      ; nop"},
    {42, 0x3c00218fbb8131ccull, "sampid rf15                   ; nop"},
    {42, 0x3c002190bb8141ccull, "barrierid rf16                ; nop"},
    {42, 0x3c002191bb8151ccull, "tmuwt rf17                    ; nop"},
    {42, 0x3c002192bb81e1ccull, "vpmsetup rf18, rf7            ; nop"},
    {42, 0x3c002193bb8161ccull, "vpmwt rf19                    ; nop"},
    {42, 0x3c002194bb8171ccull, "flafirst rf20                 ; nop"},
    {42, 0x3c002195bb8181ccull, "flnafirst rf21                ; nop"},
    {42, 0x3c002196bc8061ccull, "ldvpmv_in rf22, rf7           ; nop"},
    {42, 0x3c003197bc8011ccull, "ldvpmv_out rf23, r1           ; nop"},
    {42, 0x3c002198bc80f1ccull, "ldvpmd_in rf24, rf12          ; nop"},
    {42, 0x3c003199bc80e1ccull, "ldvpmd_out rf25, rf7          ; nop"},
    {42, 0x3c00219abc8161ccull, "ldvpmp rf26, rf7              ; nop"},
    {42, 0x3c00219bbc8191ccull, "rsqrt rf27, r1                ; nop"},
    {42, 0x3c00219cbc8271ccull, "exp rf28, rf12                ; nop"},
    {42, 0x3c00219dbc82e1ccull, "log rf29, rf7                 ; nop"},
    {42, 0x3c00219ebc8361ccull, "sin rf30, rf7                 ; nop"},
    {42, 0x3c00219fbc8391ccull, "rsqrt2 rf31, r1               ; nop"},
    {42, 0x3c0021a0bd8371ccull, "ldvpmg_in rf32, rf12, rf7     ; nop"},
    {42, 0x3c0031a1bd8361ccull, "ldvpmg_out rf33, rf7, rf7     ; nop"},
    {42, 0x3c0021a2c583e1ccull, "fcmp rf34, rf7, rf12          ; nop"},
    {42, 0x3c0021a2d583e1ccull, "fcmp rf34.l, rf7, rf12        ; nop"},
    {42, 0x3c0021a2e583e1ccull, "fcmp rf34.h, rf7, rf12        ; nop"},
    {42, 0x3c0021a2c183e1ccull, "fcmp rf34, rf7.abs, rf12      ; nop"},
    {42, 0x3c0021a2d183e1ccull, "fcmp rf34.l, rf7.abs, rf12    ; nop"},
    {42, 0x3c0021a2e183e1ccull, "fcmp rf34.h, rf7.abs, rf12    ; nop"},
    {42, 0x3c0021a2c983e1ccull, "fcmp rf34, rf7.l, rf12        ; nop"},
    {42, 0x3c0021a2d983e1ccull, "fcmp rf34.l, rf7.l, rf12      ; nop"},
    {42, 0x3c0021a2e983e1ccull, "fcmp rf34.h, rf7.l, rf12      ; nop"},
    {42, 0x3c0021a2cd83e1ccull, "fcmp rf34, rf7.h, rf12        ; nop"},
    {42, 0x3c0021a2dd83e1ccull, "fcmp rf34.l, rf7.h, rf12      ; nop"},
    {42, 0x3c0021a2ed83e1ccull, "fcmp rf34.h, rf7.h, rf12      ; nop"},
    {42, 0x3c0021a3f08291ccull, "vfmax rf35, r1, r5            ; nop"},
    {42, 0x3c0021a3f18291ccull, "vfmax rf35, r1.ff, r5         ; nop"},
    {42, 0x3c0021a3f28291ccull, "vfmax rf35, r1.ll, r5         ; nop"},
    {42, 0x3c0021a3f38291ccull, "vfmax rf35, r1.hh, r5         ; nop"},
    {42, 0x3c0021a3f48291ccull, "vfmax rf35, r1.swp, r5        ; nop"},
    {42, 0x3c0021a4f58071ccull, "fround rf36, rf12             ; nop"},
    {42, 0x3c0021a4f580f1ccull, "fround rf36.l, rf12           ; nop"},
    {42, 0x3c0021a4f58171ccull, "fround rf36.h, rf12           ; nop"},
    {42, 0x3c0021a5f581e1ccull, "ftoin rf37, rf7               ; nop"},
    {42, 0x3c0021a5f981e1ccull, "ftoin rf37, rf7.l             ; nop"},
    {42, 0x3c0021a5fd81e1ccull, "ftoin rf37, rf7.h             ; nop"},
    {42, 0x3c0021a6f58261ccull, "ftrunc rf38, rf7              ; nop"},
    {42, 0x3c0021a6f582e1ccull, "ftrunc rf38.l, rf7            ; nop"},
    {42, 0x3c0021a6f58361ccull, "ftrunc rf38.h, rf7            ; nop"},
    {42, 0x3c0021a6f98261ccull, "ftrunc rf38, rf7.l            ; nop"},
    {42, 0x3c0021a6f982e1ccull, "ftrunc rf38.l, rf7.l          ; nop"},
    {42, 0x3c0021a6f98361ccull, "ftrunc rf38.h, rf7.l          ; nop"},
    {42, 0x3c0021a6fd8261ccull, "ftrunc rf38, rf7.h            ; nop"},
    {42, 0x3c0021a6fd82e1ccull, "ftrunc rf38.l, rf7.h          ; nop"},
    {42, 0x3c0021a6fd8361ccull, "ftrunc rf38.h, rf7.h          ; nop"},
    {42, 0x3c0021a7f58391ccull, "ftoiz rf39, r1                ; nop"},
    {42, 0x3c0021a8f68071ccull, "ffloor rf40, rf12             ; nop"},
    {42, 0x3c0021a8f680f1ccull, "ffloor rf40.l, rf12           ; nop"},
    {42, 0x3c0021a8f68171ccull, "ffloor rf40.h, rf12           ; nop"},
    {42, 0x3c0021a8fa8071ccull, "ffloor rf40, rf12.l           ; nop"},
    {42, 0x3c0021a8fa80f1ccull, "ffloor rf40.l, rf12.l         ; nop"},
    {42, 0x3c0021a8fa8171ccull, "ffloor rf40.h, rf12.l         ; nop"},
    {42, 0x3c0021a8fe8071ccull, "ffloor rf40, rf12.h           ; nop"},
    {42, 0x3c0021a8fe80f1ccull, "ffloor rf40.l, rf12.h         ; nop"},
    {42, 0x3c0021a8fe8171ccull, "ffloor rf40.h, rf12.h         ; nop"},
    {42, 0x3c0021a9f681e1ccull, "ftouz rf41, rf7               ; nop"},
    {42, 0x3c0021a9fa81e1ccull, "ftouz rf41, rf7.l             ; nop"},
    {42, 0x3c0021a9fe81e1ccull, "ftouz rf41, rf7.h             ; nop"},
    {42, 0x3c0021aaf68261ccull, "fceil rf42, rf7               ; nop"},
    {42, 0x3c0021aaf682e1ccull, "fceil rf42.l, rf7             ; nop"},
    {42, 0x3c0021aaf68361ccull, "fceil rf42.h, rf7             ; nop"},
    {42, 0x3c0021abf68391ccull, "ftoc rf43, r1                 ; nop"},
    {42, 0x3c0021abfa8391ccull, "ftoc rf43, r1.l               ; nop"},
    {42, 0x3c0021abfe8391ccull, "ftoc rf43, r1.h               ; nop"},
    {42, 0x3c0021acf78071ccull, "fdx rf44, rf12                ; nop"},
    {42, 0x3c0021acf780f1ccull, "fdx rf44.l, rf12              ; nop"},
    {42, 0x3c0021acf78171ccull, "fdx rf44.h, rf12              ; nop"},
    {42, 0x3c0021acfb8071ccull, "fdx rf44, rf12.l              ; nop"},
    {42, 0x3c0021acfb80f1ccull, "fdx rf44.l, rf12.l            ; nop"},
    {42, 0x3c0021acfb8171ccull, "fdx rf44.h, rf12.l            ; nop"},
    {42, 0x3c0021acff8071ccull, "fdx rf44, rf12.h              ; nop"},
    {42, 0x3c0021acff80f1ccull, "fdx rf44.l, rf12.h            ; nop"},
    {42, 0x3c0021acff8171ccull, "fdx rf44.h, rf12.h            ; nop"},
    {42, 0x3c0021adf78261ccull, "fdy rf45, rf7                 ; nop"},
    {42, 0x3c0021adf782e1ccull, "fdy rf45.l, rf7               ; nop"},
    {42, 0x3c0021adf78361ccull, "fdy rf45.h, rf7               ; nop"},
    {42, 0x3c002180f883e1ccull, "stvpmv rf7, rf12              ; nop"},
    {42, 0x3c002181f88291ccull, "stvpmd r1, r5                 ; nop"},
    {42, 0x3c002182f88371ccull, "stvpmp rf12, rf7              ; nop"},
    {42, 0x3c0021b1fc8061ccull, "itof rf49, rf7                ; nop"},
    {42, 0x3c0021b1fc80e1ccull, "itof rf49.l, rf7              ; nop"},
    {42, 0x3c0021b1fc8161ccull, "itof rf49.h, rf7              ; nop"},
    {42, 0x3c00218afc81e1ccull, "clz rf10, rf7                 ; nop"},
    {42, 0x3c00218bfc8211ccull, "utof rf11, r1                 ; nop"},
    {42, 0x3c00218bfc8291ccull, "utof rf11.l, r1               ; nop"},
    {42, 0x3c00218bfc8311ccull, "utof rf11.h, r1               ; nop"},
    {42, 0x04001506bbf801ccull, "nop                           ; add rf20, rf7, rf12"},
    {42, 0x08001546bba401ccull, "nop                           ; sub rf21, r1, r5"},
    {42, 0x0c001586bbdc01ccull, "nop                           ; umul24 rf22, rf12, rf7"},
    {42, 0x100015c6bbd801ccull, "nop                           ; vfmul rf23, rf7, rf7"},
    {42, 0x140015c6bbd801ccull, "nop                           ; vfmul rf23, rf7.ff, rf7"},
    {42, 0x180015c6bbd801ccull, "nop                           ; vfmul rf23, rf7.ll, rf7"},
    {42, 0x1c0015c6bbd801ccull, "nop                           ; vfmul rf23, rf7.hh, rf7"},
    {42, 0x200015c6bbd801ccull, "nop                           ; vfmul rf23, rf7.swp, rf7"},
    {42, 0x24001606bbf801ccull, "nop                           ; smul24 rf24, rf7, rf12"},
    {42, 0x28001646bba401ccull, "nop                           ; multop rf25, r1, r5"},
    {42, 0x38001686bb3c01ccull, "nop                           ; fmov rf26, rf12"},
    {42, 0x38001686bbbc01ccull, "nop                           ; fmov rf26.l, rf12"},
    {42, 0x3c001686bb3c01ccull, "nop                           ; fmov rf26.h, rf12"},
    {42, 0x38001686bb1c01ccull, "nop                           ; fmov rf26, rf12.abs"},
    {42, 0x38001686bb9c01ccull, "nop                           ; fmov rf26.l, rf12.abs"},
    {42, 0x3c001686bb1c01ccull, "nop                           ; fmov rf26.h, rf12.abs"},
    {42, 0x38001686bb5c01ccull, "nop                           ; fmov rf26, rf12.l"},
    {42, 0x38001686bbdc01ccull, "nop                           ; fmov rf26.l, rf12.l"},
    {42, 0x3c001686bb5c01ccull, "nop                           ; fmov rf26.h, rf12.l"},
    {42, 0x38001686bb7c01ccull, "nop                           ; fmov rf26, rf12.h"},
    {42, 0x38001686bbfc01ccull, "nop                           ; fmov rf26.l, rf12.h"},
    {42, 0x3c001686bb7c01ccull, "nop                           ; fmov rf26.h, rf12.h"},
    {42, 0x3c0016c6bbf801ccull, "nop                           ; mov rf27, rf7"},
    {42, 0x3c001706bb8001ccull, "nop                           ; nop"},
    {42, 0x54001746bba401ccull, "nop                           ; fmul rf29, r1, r5"},
    {42, 0x94001746bba401ccull, "nop                           ; fmul rf29.l, r1, r5"},
    {42, 0xd4001746bba401ccull, "nop                           ; fmul rf29.h, r1, r5"},
    {42, 0x44001746bba401ccull, "nop                           ; fmul rf29, r1.abs, r5"},
    {42, 0x84001746bba401ccull, "nop                           ; fmul rf29.l, r1.abs, r5"},
    {42, 0xc4001746bba401ccull, "nop                           ; fmul rf29.h, r1.abs, r5"},
    {42, 0x64001746bba401ccull, "nop                           ; fmul rf29, r1.l, r5"},
    {42, 0xa4001746bba401ccull, "nop                           ; fmul rf29.l, r1.l, r5"},
    {42, 0xe4001746bba401ccull, "nop                           ; fmul rf29.h, r1.l, r5"},
    {42, 0x74001746bba401ccull, "nop                           ; fmul rf29, r1.h, r5"},
    {42, 0xb4001746bba401ccull, "nop                           ; fmul rf29.l, r1.h, r5"},
    {42, 0xf4001746bba401ccull, "nop                           ; fmul rf29.h, r1.h, r5"},
    {42, 0x3c003000b6fb6040ull, "or r0, rf1, rf1               ; mov r0, rf1"},
    {42, 0x3c003041b6fb6040ull, "or r1, rf1, rf1               ; mov r1, rf1"},
    {42, 0x3c003082b6fb6040ull, "or r2, rf1, rf1               ; mov r2, rf1"},
    {42, 0x3c0030c3b6fb6040ull, "or r3, rf1, rf1               ; mov r3, rf1"},
    {42, 0x3c003104b6fb6040ull, "or r4, rf1, rf1               ; mov r4, rf1"},
    {42, 0x3c003145b6fb6040ull, "or r5, rf1, rf1               ; mov r5, rf1"},
    {42, 0x3c003186b6fb6040ull, "or -, rf1, rf1                ; mov -, rf1"},
    {42, 0x3c0031c7b6fb6040ull, "or tlb, rf1, rf1              ; mov tlb, rf1"},
    {42, 0x3c003208b6fb6040ull, "or tlbu, rf1, rf1             ; mov tlbu, rf1"},
    {42, 0x3c003249b6fb6040ull, "or unifa, rf1, rf1            ; mov unifa, rf1"},
    {42, 0x3c0032cbb6fb6040ull, "or tmud, rf1, rf1             ; mov tmud, rf1"},
    {42, 0x3c00330cb6fb6040ull, "or tmua, rf1, rf1             ; mov tmua, rf1"},
    {42, 0x3c00334db6fb6040ull, "or tmuau, rf1, rf1            ; mov tmuau, rf1"},
    {42, 0x3c003410b6fb6040ull, "or sync, rf1, rf1             ; mov sync, rf1"},
    {42, 0x3c003451b6fb6040ull, "or syncu, rf1, rf1            ; mov syncu, rf1"},
    {42, 0x3c003492b6fb6040ull, "or syncb, rf1, rf1            ; mov syncb, rf1"},
    {42, 0x3c0034d3b6fb6040ull, "or recip, rf1, rf1            ; mov recip, rf1"},
    {42, 0x3c003514b6fb6040ull, "or rsqrt, rf1, rf1            ; mov rsqrt, rf1"},
    {42, 0x3c003555b6fb6040ull, "or exp, rf1, rf1              ; mov exp, rf1"},
    {42, 0x3c003596b6fb6040ull, "or log, rf1, rf1              ; mov log, rf1"},
    {42, 0x3c0035d7b6fb6040ull, "or sin, rf1, rf1              ; mov sin, rf1"},
    {42, 0x3c003618b6fb6040ull, "or rsqrt2, rf1, rf1           ; mov rsqrt2, rf1"},
    {42, 0x3c003820b6fb6040ull, "or tmuc, rf1, rf1             ; mov tmuc, rf1"},
    {42, 0x3c003861b6fb6040ull, "or tmus, rf1, rf1             ; mov tmus, rf1"},
    {42, 0x3c0038a2b6fb6040ull, "or tmut, rf1, rf1             ; mov tmut, rf1"},
    {42, 0x3c0038e3b6fb6040ull, "or tmur, rf1, rf1             ; mov tmur, rf1"},
    {42, 0x3c003924b6fb6040ull, "or tmui, rf1, rf1             ; mov tmui, rf1"},
    {42, 0x3c003965b6fb6040ull, "or tmub, rf1, rf1             ; mov tmub, rf1"},
    {42, 0x3c0039a6b6fb6040ull, "or tmudref, rf1, rf1          ; mov tmudref, rf1"},
    {42, 0x3c0039e7b6fb6040ull, "or tmuoff, rf1, rf1           ; mov tmuoff, rf1"},
    {42, 0x3c003a28b6fb6040ull, "or tmuscm, rf1, rf1           ; mov tmuscm, rf1"},
    {42, 0x3c003a69b6fb6040ull, "or tmusf, rf1, rf1            ; mov tmusf, rf1"},
    {42, 0x3c003aaab6fb6040ull, "or tmuslod, rf1, rf1          ; mov tmuslod, rf1"},
    {42, 0x3c003aebb6fb6040ull, "or tmuhs, rf1, rf1            ; mov tmuhs, rf1"},
    {42, 0x3c003b2cb6fb6040ull, "or tmuhscm, rf1, rf1          ; mov tmuhscm, rf1"},
    {42, 0x3c003b6db6fb6040ull, "or tmuhsf, rf1, rf1           ; mov tmuhsf, rf1"},
    {42, 0x3c003baeb6fb6040ull, "or tmuhslod, rf1, rf1         ; mov tmuhslod, rf1"},
    {42, 0x3c003df7b6fb6040ull, "or r5rep, rf1, rf1            ; mov r5rep, rf1"},
    {42, 0x0800008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0"},
    {42, 0x0820008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw"},
    {42, 0x0840008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldunif"},
    {42, 0x0860008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw; ldunif"},
    {42, 0x0881c08138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldtmu.rf7"},
    {42, 0x08b1008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw; ldtmu.r4"},
    {42, 0x08c2408138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldtmu.rf9; ldunif"},
    {42, 0x08e2808138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw; ldtmu.rf10; ldunif"},
    {42, 0x0902c08138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldvary.rf11"},
    {42, 0x0931008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw; ldvary.r4"},
    {42, 0x0943408138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldvary.rf13; ldunif"},
    {42, 0x0963808138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw; ldvary.rf14; ldunif"},
    {42, 0x0983c08138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldunifrf.rf15"},
    {42, 0x09b1008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw; ldunifrf.r4"},
    {42, 0x09c4408138038028ull, "add rf1, r0, 0x3f800000       ; sub rf2, r0, r0             ; ldvary.rf17"},
    {42, 0x09e0008138038028ull, "add rf1, r0, 0x3f800000       ; sub rf2, r0, r0"},
    {42, 0x0a04c08138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldtlb.rf19"},
    {42, 0x0a31008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldtlbu.r4"},
    {42, 0x0a40008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; wrtmuc"},
    {42, 0x0a60008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw; wrtmuc"},
    {42, 0x0a85c08138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldvary.rf23; wrtmuc"},
    {42, 0x0ab1008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; thrsw; ldvary.r4; wrtmuc"},
    {42, 0x0ac0008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ucb"},
    {42, 0x0ae0008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; rot"},
    {42, 0x0b00008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldunifa"},
    {42, 0x0b31008138038028ull, "add rf1, r0, rf40             ; sub rf2, r0, r0             ; ldunifarf.r4"},
    {42, 0x0be8808138038028ull, "add rf1, r0, 0x3f800000       ; sub rf2, r0, r0             ; ldtmu.rf34"},
    {42, 0x02ffc958ff000000ull, "b  zero_addr+0xffffc958"},
    {42, 0x02ffc958ff001000ull, "b  -13992"},
    {42, 0x02ffc958ff002000ull, "b  lri"},
    {42, 0x02ffc958ff003000ull, "b  rf0"},
    {42, 0x02ffdb92ff20c240ull, "bu.a0p  zero_addr+0xffffdb90, r:unif"},
    {42, 0x02ffdb92ff215240ull, "bu.a0p  -9328, lri"},
    {42, 0x02ffdb92ff21e240ull, "bu.a0p  lri, rf9"},
    {42, 0x02ffdb92ff207240ull, "bu.a0p  rf9, a:unif"},
    {42, 0x02ffedcbff400480ull, "b.na0q  zero_addr+0xffffedc8"},
    {42, 0x02ffedcbff401480ull, "b.na0q  -4664"},
    {42, 0x02ffedcbff402480ull, "b.na0q  lri"},
    {42, 0x02ffedcbff403480ull, "b.na0q  rf18"},
    {42, 0x020000040001c6c0ull, "bu.alla  zero_addr+0x00000000, rf27"},
    {42, 0x02000004000056c0ull, "bu.alla  0, a:unif"},
    {42, 0x020000040000e6c0ull, "bu.alla  lri, r:unif"},
    {42, 0x02000004000176c0ull, "bu.alla  rf27, lri"},
    {42, 0x0200123d00200900ull, "b.anynap  zero_addr+0x00001238"},
    {42, 0x0200123d00201900ull, "b.anynap  4664"},
    {42, 0x0200123d00202900ull, "b.anynap  lri"},
    {42, 0x0200123d00203900ull, "b.anynap  rf36"},
    {42, 0x020024760040cb40ull, "bu.anyaq  zero_addr+0x00002470, r:unif"},
    {42, 0x0200247600415b40ull, "bu.anyaq  9328, lri"},
    {42, 0x020024760041eb40ull, "bu.anyaq  lri, rf45"},
    {42, 0x0200247600407b40ull, "bu.anyaq  rf45, a:unif"},
    {42, 0x020036af00000d80ull, "b.allna  zero_addr+0x000036a8"},
    {42, 0x020036af00001d80ull, "b.allna  13992"},
    {42, 0x020036af00002d80ull, "b.allna  lri"},
    {42, 0x020036af00003d80ull, "b.allna  rf54"},
    {71, 0x3800218a0503f1ccull, "fadd rf10, rf7, rf12          ; nop"},
    {71, 0x3800218a1503f1ccull, "fadd rf10.l, rf7, rf12        ; nop"},
    {71, 0x3800218a2503f1ccull, "fadd rf10.h, rf7, rf12        ; nop"},
    {71, 0x3800218a0003f1ccull, "fadd rf10, rf7.abs, rf12.abs  ; nop"},
    {71, 0x3800218a1003f1ccull, "fadd rf10.l, rf7.abs, rf12.abs; nop"},
    {71, 0x3800218a2003f1ccull, "fadd rf10.h, rf7.abs, rf12.abs; nop"},
    {71, 0x3800218a0a03f1ccull, "fadd rf10, rf7.l, rf12.l      ; nop"},
    {71, 0x3800218a1a03f1ccull, "fadd rf10.l, rf7.l, rf12.l    ; nop"},
    {71, 0x3800218a2a03f1ccull, "fadd rf10.h, rf7.l, rf12.l    ; nop"},
    {71, 0x3800218a0f03f1ccull, "fadd rf10, rf7.h, rf12.h      ; nop"},
    {71, 0x3800218a1f03f1ccull, "fadd rf10.l, rf7.h, rf12.h    ; nop"},
    {71, 0x3800218a2f03f1ccull, "fadd rf10.h, rf7.h, rf12.h    ; nop"},
    {71, 0x3800218b0503f307ull, "faddnf rf11, rf12, rf7        ; nop"},
    {71, 0x3800218b1503f307ull, "faddnf rf11.l, rf12, rf7      ; nop"},
    {71, 0x3800218b2503f307ull, "faddnf rf11.h, rf12, rf7      ; nop"},
    {71, 0x3800218b0403f1ccull, "faddnf rf11, rf7, rf12.abs    ; nop"},
    {71, 0x3800218b1403f1ccull, "faddnf rf11.l, rf7, rf12.abs  ; nop"},
    {71, 0x3800218b2403f1ccull, "faddnf rf11.h, rf7, rf12.abs  ; nop"},
    {71, 0x3800218b0903f307ull, "faddnf rf11, rf12.l, rf7      ; nop"},
    {71, 0x3800218b1903f307ull, "faddnf rf11.l, rf12.l, rf7    ; nop"},
    {71, 0x3800218b2903f307ull, "faddnf rf11.h, rf12.l, rf7    ; nop"},
    {71, 0x3800218b0d03f307ull, "faddnf rf11, rf12.h, rf7      ; nop"},
    {71, 0x3800218b1d03f307ull, "faddnf rf11.l, rf12.h, rf7    ; nop"},
    {71, 0x3800218b2d03f307ull, "faddnf rf11.h, rf12.h, rf7    ; nop"},
    {71, 0x3800218c3503f03full, "vfpack rf12, rf0, rf63        ; nop"},
    {71, 0x3800218c3903f03full, "vfpack rf12, rf0.l, rf63      ; nop"},
    {71, 0x3800218c3d03f03full, "vfpack rf12, rf0.h, rf63      ; nop"},
    {71, 0x3800218d3803f145ull, "add rf13, rf5, rf5            ; nop"},
    {71, 0x3800218e3c03f1ccull, "sub rf14, rf7, rf12           ; nop"},
    {71, 0x3800218f4503f307ull, "fsub rf15, rf12, rf7          ; nop"},
    {71, 0x3800218f5503f307ull, "fsub rf15.l, rf12, rf7        ; nop"},
    {71, 0x3800218f6503f307ull, "fsub rf15.h, rf12, rf7        ; nop"},
    {71, 0x3800218f4103f307ull, "fsub rf15, rf12.abs, rf7      ; nop"},
    {71, 0x3800218f5103f307ull, "fsub rf15.l, rf12.abs, rf7    ; nop"},
    {71, 0x3800218f6103f307ull, "fsub rf15.h, rf12.abs, rf7    ; nop"},
    {71, 0x3800218f4903f307ull, "fsub rf15, rf12.l, rf7        ; nop"},
    {71, 0x3800218f5903f307ull, "fsub rf15.l, rf12.l, rf7      ; nop"},
    {71, 0x3800218f6903f307ull, "fsub rf15.h, rf12.l, rf7      ; nop"},
    {71, 0x3800218f4d03f307ull, "fsub rf15, rf12.h, rf7        ; nop"},
    {71, 0x3800218f5d03f307ull, "fsub rf15.l, rf12.h, rf7      ; nop"},
    {71, 0x3800218f6d03f307ull, "fsub rf15.h, rf12.h, rf7      ; nop"},
    {71, 0x380021907803f03full, "min rf16, rf0, rf63           ; nop"},
    {71, 0x380021917903f145ull, "max rf17, rf5, rf5            ; nop"},
    {71, 0x380021927a03f1ccull, "umin rf18, rf7, rf12          ; nop"},
    {71, 0x380021937b03f307ull, "umax rf19, rf12, rf7          ; nop"},
    {71, 0x380021947c03f03full, "shl rf20, rf0, rf63           ; nop"},
    {71, 0x380021957d03f145ull, "shr rf21, rf5, rf5            ; nop"},
    {71, 0x380021967e03f1ccull, "asr rf22, rf7, rf12           ; nop"},
    {71, 0x380021977f03f307ull, "ror rf23, rf12, rf7           ; nop"},
    {71, 0x380021988503f03full, "fmin rf24, rf0, rf63          ; nop"},
    {71, 0x380021989503f03full, "fmin rf24.l, rf0, rf63        ; nop"},
    {71, 0x38002198a503f03full, "fmin rf24.h, rf0, rf63        ; nop"},
    {71, 0x380021988103f03full, "fmin rf24, rf0.abs, rf63      ; nop"},
    {71, 0x380021989103f03full, "fmin rf24.l, rf0.abs, rf63    ; nop"},
    {71, 0x38002198a103f03full, "fmin rf24.h, rf0.abs, rf63    ; nop"},
    {71, 0x380021988603ffc0ull, "fmin rf24, rf63, rf0.l        ; nop"},
    {71, 0x380021989603ffc0ull, "fmin rf24.l, rf63, rf0.l      ; nop"},
    {71, 0x38002198a603ffc0ull, "fmin rf24.h, rf63, rf0.l      ; nop"},
    {71, 0x380021988703ffc0ull, "fmin rf24, rf63, rf0.h        ; nop"},
    {71, 0x380021989703ffc0ull, "fmin rf24.l, rf63, rf0.h      ; nop"},
    {71, 0x38002198a703ffc0ull, "fmin rf24.h, rf63, rf0.h      ; nop"},
    {71, 0x3800219ab003f1ccull, "vfmin rf26, rf7, rf12         ; nop"},
    {71, 0x3800219ab103f1ccull, "vfmin rf26, rf7.ff, rf12      ; nop"},
    {71, 0x3800219ab203f1ccull, "vfmin rf26, rf7.ll, rf12      ; nop"},
    {71, 0x3800219ab303f1ccull, "vfmin rf26, rf7.hh, rf12      ; nop"},
    {71, 0x3800219ab403f1ccull, "vfmin rf26, rf7.swp, rf12     ; nop"},
    {71, 0x3800219bb503f307ull, "and rf27, rf12, rf7           ; nop"},
    {71, 0x3800219cb603f03full, "or rf28, rf0, rf63            ; nop"},
    {71, 0x3800219db703f145ull, "xor rf29, rf5, rf5            ; nop"},
    {71, 0x3800219eb803f1ccull, "vadd rf30, rf7, rf12          ; nop"},
    {71, 0x3800219fb903f307ull, "vsub rf31, rf12, rf7          ; nop"},
    {71, 0x380021a0ba03f000ull, "not rf32, rf0                 ; nop"},
    {71, 0x380021a1ba03f141ull, "neg rf33, rf5                 ; nop"},
    {71, 0x380021a2ba03f1c2ull, "flapush rf34, rf7             ; nop"},
    {71, 0x380021a3ba03f303ull, "flbpush rf35, rf12            ; nop"},
    {71, 0x380021a4ba03f004ull, "flpop rf36, rf0               ; nop"},
    {71, 0x380021a5bc03f160ull, "recip rf37, rf5               ; nop"},
    {71, 0x380021a6ba03f1c6ull, "setmsf rf38, rf7              ; nop"},
    {71, 0x380021a7ba03f307ull, "setrevf rf39, rf12            ; nop"},
    {71, 0x380021a8bb03f000ull, "nop                           ; nop"},
    {71, 0x380021a9bb03f141ull, "tidx rf41                     ; nop"},
    {71, 0x380021aabb03f1c2ull, "eidx rf42                     ; nop"},
    {71, 0x380021abbb03f303ull, "lr rf43                       ; nop"},
    {71, 0x380021acbb03f004ull, "vfla rf44                     ; nop"},
    {71, 0x380021adbb03f145ull, "vflna rf45                    ; nop"},
    {71, 0x380021aebb03f1c6ull, "vflb rf46                     ; nop"},
    {71, 0x380021afbb03f307ull, "vflnb rf47                    ; nop"},
    {71, 0x380021b0bb03f020ull, "fxcd rf48                     ; nop"},
    {71, 0x380021b1bb03f148ull, "xcd rf49                      ; nop"},
    {71, 0x3800218abb03f1e4ull, "fycd rf10                     ; nop"},
    {71, 0x3800218bbb03f309ull, "ycd rf11                      ; nop"},
    {71, 0x3800218cbb03f00aull, "msf rf12                      ; nop"},
    {71, 0x3800218dbb03f14bull, "revf rf13                     ; nop"},
    {71, 0x3800218ebb03f1ccull, "iid rf14                      ; nop"},
    {71, 0x3800218fbb03f30dull, "sampid rf15                   ; nop"},
    {71, 0x38002190bb03f00eull, "barrierid rf16                ; nop"},
    {71, 0x38002191bb03f14full, "tmuwt rf17                    ; nop"},
    {71, 0x38002193bb03f310ull, "vpmwt rf19                    ; nop"},
    {71, 0x38002194bb03f011ull, "flafirst rf20                 ; nop"},
    {71, 0x38002195bb03f152ull, "flnafirst rf21                ; nop"},
    {71, 0x38002196bc03f1c0ull, "ldvpmv_in rf22, rf7           ; nop"},
    {71, 0x38003197bc03f300ull, "ldvpmv_out rf23, rf12         ; nop"},
    {71, 0x38002198bc03f001ull, "ldvpmd_in rf24, rf0           ; nop"},
    {71, 0x38003199bc03f141ull, "ldvpmd_out rf25, rf5          ; nop"},
    {71, 0x3800219abc03f1c2ull, "ldvpmp rf26, rf7              ; nop"},
    {71, 0x3800219bbc03f321ull, "rsqrt rf27, rf12              ; nop"},
    {71, 0x3800219cbc03f022ull, "exp rf28, rf0                 ; nop"},
    {71, 0x3800219dbc03f163ull, "log rf29, rf5                 ; nop"},
    {71, 0x3800219ebc03f1e4ull, "sin rf30, rf7                 ; nop"},
    {71, 0x3800219fbc03f325ull, "rsqrt2 rf31, rf12             ; nop"},
    {71, 0x380021a0bd03f03full, "ldvpmg_in rf32, rf0, rf63     ; nop"},
    {71, 0x380031a1bd03f145ull, "ldvpmg_out rf33, rf5, rf5     ; nop"},
    {71, 0x380021a2c503f1ccull, "fcmp rf34, rf7, rf12          ; nop"},
    {71, 0x380021a2c103f1ccull, "fcmp rf34, rf7.abs, rf12      ; nop"},
    {71, 0x380021a2c903f1ccull, "fcmp rf34, rf7.l, rf12        ; nop"},
    {71, 0x380021a2cd03f1ccull, "fcmp rf34, rf7.h, rf12        ; nop"},
    {71, 0x380021a3f003f307ull, "vfmax rf35, rf12, rf7         ; nop"},
    {71, 0x380021a3f103f307ull, "vfmax rf35, rf12.ff, rf7      ; nop"},
    {71, 0x380021a3f203f307ull, "vfmax rf35, rf12.ll, rf7      ; nop"},
    {71, 0x380021a3f303f307ull, "vfmax rf35, rf12.hh, rf7      ; nop"},
    {71, 0x380021a3f403f307ull, "vfmax rf35, rf12.swp, rf7     ; nop"},
    {71, 0x380021a4f503f004ull, "fround rf36, rf0              ; nop"},
    {71, 0x380021a4f503f005ull, "fround rf36.l, rf0            ; nop"},
    {71, 0x380021a4f503f006ull, "fround rf36.h, rf0            ; nop"},
    {71, 0x380021a5f503f147ull, "ftoin rf37, rf5               ; nop"},
    {71, 0x380021a5f503f143ull, "ftoin rf37, rf5.abs           ; nop"},
    {71, 0x380021a5f503f14bull, "ftoin rf37, rf5.l             ; nop"},
    {71, 0x380021a5f503f14full, "ftoin rf37, rf5.h             ; nop"},
    {71, 0x380021a6f503f1d4ull, "ftrunc rf38, rf7              ; nop"},
    {71, 0x380021a6f503f1d5ull, "ftrunc rf38.l, rf7            ; nop"},
    {71, 0x380021a6f503f1d6ull, "ftrunc rf38.h, rf7            ; nop"},
    {71, 0x380021a6f503f1d0ull, "ftrunc rf38, rf7.abs          ; nop"},
    {71, 0x380021a6f503f1d1ull, "ftrunc rf38.l, rf7.abs        ; nop"},
    {71, 0x380021a6f503f1d2ull, "ftrunc rf38.h, rf7.abs        ; nop"},
    {71, 0x380021a6f503f1d8ull, "ftrunc rf38, rf7.l            ; nop"},
    {71, 0x380021a6f503f1d9ull, "ftrunc rf38.l, rf7.l          ; nop"},
    {71, 0x380021a6f503f1daull, "ftrunc rf38.h, rf7.l          ; nop"},
    {71, 0x380021a6f503f1dcull, "ftrunc rf38, rf7.h            ; nop"},
    {71, 0x380021a6f503f1ddull, "ftrunc rf38.l, rf7.h          ; nop"},
    {71, 0x380021a6f503f1deull, "ftrunc rf38.h, rf7.h          ; nop"},
    {71, 0x380021a7f503f317ull, "ftoiz rf39, rf12              ; nop"},
    {71, 0x380021a8f503f024ull, "ffloor rf40, rf0              ; nop"},
    {71, 0x380021a8f503f025ull, "ffloor rf40.l, rf0            ; nop"},
    {71, 0x380021a8f503f026ull, "ffloor rf40.h, rf0            ; nop"},
    {71, 0x380021a8f503f020ull, "ffloor rf40, rf0.abs          ; nop"},
    {71, 0x380021a8f503f021ull, "ffloor rf40.l, rf0.abs        ; nop"},
    {71, 0x380021a8f503f022ull, "ffloor rf40.h, rf0.abs        ; nop"},
    {71, 0x380021a8f503f028ull, "ffloor rf40, rf0.l            ; nop"},
    {71, 0x380021a8f503f029ull, "ffloor rf40.l, rf0.l          ; nop"},
    {71, 0x380021a8f503f02aull, "ffloor rf40.h, rf0.l          ; nop"},
    {71, 0x380021a8f503f02cull, "ffloor rf40, rf0.h            ; nop"},
    {71, 0x380021a8f503f02dull, "ffloor rf40.l, rf0.h          ; nop"},
    {71, 0x380021a8f503f02eull, "ffloor rf40.h, rf0.h          ; nop"},
    {71, 0x380021a9f503f167ull, "ftouz rf41, rf5               ; nop"},
    {71, 0x380021a9f503f163ull, "ftouz rf41, rf5.abs           ; nop"},
    {71, 0x380021a9f503f16bull, "ftouz rf41, rf5.l             ; nop"},
    {71, 0x380021a9f503f16full, "ftouz rf41, rf5.h             ; nop"},
    {71, 0x380021aaf503f1f4ull, "fceil rf42, rf7               ; nop"},
    {71, 0x380021aaf503f1f5ull, "fceil rf42.l, rf7             ; nop"},
    {71, 0x380021aaf503f1f6ull, "fceil rf42.h, rf7             ; nop"},
    {71, 0x380021abf503f337ull, "ftoc rf43, rf12               ; nop"},
    {71, 0x380021abf503f333ull, "ftoc rf43, rf12.abs           ; nop"},
    {71, 0x380021abf503f33bull, "ftoc rf43, rf12.l             ; nop"},
    {71, 0x380021abf503f33full, "ftoc rf43, rf12.h             ; nop"},
    {71, 0x380021acf603f004ull, "fdx rf44, rf0                 ; nop"},
    {71, 0x380021acf603f005ull, "fdx rf44.l, rf0               ; nop"},
    {71, 0x380021acf603f006ull, "fdx rf44.h, rf0               ; nop"},
    {71, 0x380021acf603f000ull, "fdx rf44, rf0.abs             ; nop"},
    {71, 0x380021acf603f001ull, "fdx rf44.l, rf0.abs           ; nop"},
    {71, 0x380021acf603f002ull, "fdx rf44.h, rf0.abs           ; nop"},
    {71, 0x380021acf603f008ull, "fdx rf44, rf0.l               ; nop"},
    {71, 0x380021acf603f009ull, "fdx rf44.l, rf0.l             ; nop"},
    {71, 0x380021acf603f00aull, "fdx rf44.h, rf0.l             ; nop"},
    {71, 0x380021acf603f00cull, "fdx rf44, rf0.h               ; nop"},
    {71, 0x380021acf603f00dull, "fdx rf44.l, rf0.h             ; nop"},
    {71, 0x380021acf603f00eull, "fdx rf44.h, rf0.h             ; nop"},
    {71, 0x380021adf603f154ull, "fdy rf45, rf5                 ; nop"},
    {71, 0x380021adf603f155ull, "fdy rf45.l, rf5               ; nop"},
    {71, 0x380021adf603f156ull, "fdy rf45.h, rf5               ; nop"},
    {71, 0x38002180be03f1ccull, "stvpmv rf7, rf12              ; nop"},
    {71, 0x38002181be03f307ull, "stvpmd rf12, rf7              ; nop"},
    {71, 0x38002182be03f03full, "stvpmp rf0, rf63              ; nop"},
    {71, 0x380021b1f603f160ull, "itof rf49, rf5                ; nop"},
    {71, 0x380021b1f603f161ull, "itof rf49.l, rf5              ; nop"},
    {71, 0x380021b1f603f162ull, "itof rf49.h, rf5              ; nop"},
    {71, 0x3800218aba03f1c5ull, "clz rf10, rf7                 ; nop"},
    {71, 0x3800218bf603f324ull, "utof rf11, rf12               ; nop"},
    {71, 0x3800218bf603f325ull, "utof rf11.l, rf12             ; nop"},
    {71, 0x3800218bf603f326ull, "utof rf11.h, rf12             ; nop"},
    {71, 0x3800218c3003f03full, "vfadd rf12, rf0, rf63         ; nop"},
    {71, 0x3800218c3103f03full, "vfadd rf12, rf0.ff, rf63      ; nop"},
    {71, 0x3800218c3203f03full, "vfadd rf12, rf0.ll, rf63      ; nop"},
    {71, 0x3800218c3303f03full, "vfadd rf12, rf0.hh, rf63      ; nop"},
    {71, 0x3800218c3403f03full, "vfadd rf12, rf0.swp, rf63     ; nop"},
    {71, 0x3800218d7003f145ull, "vfsub rf13, rf5, rf5          ; nop"},
    {71, 0x3800218d7103f145ull, "vfsub rf13, rf5.ff, rf5       ; nop"},
    {71, 0x3800218d7203f145ull, "vfsub rf13, rf5.ll, rf5       ; nop"},
    {71, 0x3800218d7303f145ull, "vfsub rf13, rf5.hh, rf5       ; nop"},
    {71, 0x3800218d7403f145ull, "vfsub rf13, rf5.swp, rf5      ; nop"},
    {71, 0x3800218ed003f1ccull, "vfcmp rf14, rf7, rf12         ; nop"},
    {71, 0x3800218fbf03f300ull, "vfmov rf15, rf12              ; nop"},
    {71, 0x38002190bf03f005ull, "vfabs rf16, rf0               ; nop"},
    {71, 0x38002191bf03f14aull, "vfneg rf17, rf5               ; nop"},
    {71, 0x38002192bf03f1cfull, "vfnab rf18, rf7               ; nop"},
    {71, 0x38002193f903f304ull, "fmov rf19, rf12               ; nop"},
    {71, 0x38002193f903f305ull, "fmov rf19.l, rf12             ; nop"},
    {71, 0x38002193f903f306ull, "fmov rf19.h, rf12             ; nop"},
    {71, 0x38002193f903f300ull, "fmov rf19, rf12.abs           ; nop"},
    {71, 0x38002193f903f301ull, "fmov rf19.l, rf12.abs         ; nop"},
    {71, 0x38002193f903f302ull, "fmov rf19.h, rf12.abs         ; nop"},
    {71, 0x38002193f903f308ull, "fmov rf19, rf12.l             ; nop"},
    {71, 0x38002193f903f309ull, "fmov rf19.l, rf12.l           ; nop"},
    {71, 0x38002193f903f30aull, "fmov rf19.h, rf12.l           ; nop"},
    {71, 0x38002193f903f30cull, "fmov rf19, rf12.h             ; nop"},
    {71, 0x38002193f903f30dull, "fmov rf19.l, rf12.h           ; nop"},
    {71, 0x38002193f903f30eull, "fmov rf19.h, rf12.h           ; nop"},
    {71, 0x38002193f903f310ull, "fmov rf19, rf12.sat           ; nop"},
    {71, 0x38002193f903f311ull, "fmov rf19.l, rf12.sat         ; nop"},
    {71, 0x38002193f903f312ull, "fmov rf19.h, rf12.sat         ; nop"},
    {71, 0x38002193f903f314ull, "fmov rf19, rf12.nsat          ; nop"},
    {71, 0x38002193f903f315ull, "fmov rf19.l, rf12.nsat        ; nop"},
    {71, 0x38002193f903f316ull, "fmov rf19.h, rf12.nsat        ; nop"},
    {71, 0x38002193f903f318ull, "fmov rf19, rf12.max0          ; nop"},
    {71, 0x38002193f903f319ull, "fmov rf19.l, rf12.max0        ; nop"},
    {71, 0x38002193f903f31aull, "fmov rf19.h, rf12.max0        ; nop"},
    {71, 0x38002194f903f003ull, "mov rf20, rf0                 ; nop"},
    {71, 0x38002195f703f145ull, "vpack rf21, rf5, rf5          ; nop"},
    {71, 0x38002196f803f1ccull, "v8pack rf22, rf7, rf12        ; nop"},
    {71, 0x38002197fa03f307ull, "v10pack rf23, rf12, rf7       ; nop"},
    {71, 0x38002198fb03f03full, "v11fpack rf24, rf0, rf63      ; nop"},
    {71, 0x38002199bc03f166ull, "ballot rf25, rf5              ; nop"},
    {71, 0x3800219abc03f1e7ull, "bcastf rf26, rf7              ; nop"},
    {71, 0x3800219bbc03f328ull, "alleq rf27, rf12              ; nop"},
    {71, 0x3800219cbc03f029ull, "allfeq rf28, rf0              ; nop"},
    {71, 0x3800219dfc03f145ull, "rotq rf29, rf5, rf5           ; nop"},
    {71, 0x3800219efd03f1ccull, "rot rf30, rf7, rf12           ; nop"},
    {71, 0x3800219ffe03f307ull, "shuffle rf31, rf12, rf7       ; nop"},
    {71, 0x380021a0bb03f030ull, "setnnmode_uu                  ; nop"},
    {71, 0x380021a1bb03f171ull, "setnnmode_su                  ; nop"},
    {71, 0x380021a2bb03f1f2ull, "setnnmode_us                  ; nop"},
    {71, 0x380021a3bb03f333ull, "setnnmode_ss                  ; nop"},
    {71, 0x04001506bb1cc000ull, "nop                           ; add rf20, rf7, rf12"},
    {71, 0x08001546bb307000ull, "nop                           ; sub rf21, rf12, rf7"},
    {71, 0x0c001586bb03f000ull, "nop                           ; umul24 rf22, rf0, rf63"},
    {71, 0x100015c6bb145000ull, "nop                           ; vfmul rf23, rf5, rf5"},
    {71, 0x140015c6bb145000ull, "nop                           ; vfmul rf23, rf5.ff, rf5"},
    {71, 0x180015c6bb145000ull, "nop                           ; vfmul rf23, rf5.ll, rf5"},
    {71, 0x1c0015c6bb145000ull, "nop                           ; vfmul rf23, rf5.hh, rf5"},
    {71, 0x200015c6bb145000ull, "nop                           ; vfmul rf23, rf5.swp, rf5"},
    {71, 0x24001606bb1cc000ull, "nop                           ; smul24 rf24, rf7, rf12"},
    {71, 0x28001646bb307000ull, "nop                           ; multop rf25, rf12, rf7"},
    {71, 0x38001686bb004000ull, "nop                           ; fmov rf26, rf0"},
    {71, 0x38001686bb005000ull, "nop                           ; fmov rf26.l, rf0"},
    {71, 0x38001686bb006000ull, "nop                           ; fmov rf26.h, rf0"},
    {71, 0x38001686bb000000ull, "nop                           ; fmov rf26, rf0.abs"},
    {71, 0x38001686bb001000ull, "nop                           ; fmov rf26.l, rf0.abs"},
    {71, 0x38001686bb002000ull, "nop                           ; fmov rf26.h, rf0.abs"},
    {71, 0x38001686bb008000ull, "nop                           ; fmov rf26, rf0.l"},
    {71, 0x38001686bb009000ull, "nop                           ; fmov rf26.l, rf0.l"},
    {71, 0x38001686bb00a000ull, "nop                           ; fmov rf26.h, rf0.l"},
    {71, 0x38001686bb00c000ull, "nop                           ; fmov rf26, rf0.h"},
    {71, 0x38001686bb00d000ull, "nop                           ; fmov rf26.l, rf0.h"},
    {71, 0x38001686bb00e000ull, "nop                           ; fmov rf26.h, rf0.h"},
    {71, 0x38001686bb010000ull, "nop                           ; fmov rf26, rf0.sat"},
    {71, 0x38001686bb011000ull, "nop                           ; fmov rf26.l, rf0.sat"},
    {71, 0x38001686bb012000ull, "nop                           ; fmov rf26.h, rf0.sat"},
    {71, 0x38001686bb014000ull, "nop                           ; fmov rf26, rf0.nsat"},
    {71, 0x38001686bb015000ull, "nop                           ; fmov rf26.l, rf0.nsat"},
    {71, 0x38001686bb016000ull, "nop                           ; fmov rf26.h, rf0.nsat"},
    {71, 0x38001686bb018000ull, "nop                           ; fmov rf26, rf0.max0"},
    {71, 0x38001686bb019000ull, "nop                           ; fmov rf26.l, rf0.max0"},
    {71, 0x38001686bb01a000ull, "nop                           ; fmov rf26.h, rf0.max0"},
    {71, 0x380016c6bb143000ull, "nop                           ; mov rf27, rf5"},
    {71, 0x380016c6bb147000ull, "nop                           ; mov rf27, rf5.ul"},
    {71, 0x380016c6bb14b000ull, "nop                           ; mov rf27, rf5.uh"},
    {71, 0x380016c6bb14f000ull, "nop                           ; mov rf27, rf5.il"},
    {71, 0x380016c6bb153000ull, "nop                           ; mov rf27, rf5.ih"},
    {71, 0x38001706bb1ff000ull, "nop                           ; nop"},
    {71, 0x54001746bb307000ull, "nop                           ; fmul rf29, rf12, rf7"},
    {71, 0x94001746bb307000ull, "nop                           ; fmul rf29.l, rf12, rf7"},
    {71, 0xd4001746bb307000ull, "nop                           ; fmul rf29.h, rf12, rf7"},
    {71, 0x44001746bb307000ull, "nop                           ; fmul rf29, rf12.abs, rf7"},
    {71, 0x84001746bb307000ull, "nop                           ; fmul rf29.l, rf12.abs, rf7"},
    {71, 0xc4001746bb307000ull, "nop                           ; fmul rf29.h, rf12.abs, rf7"},
    {71, 0x64001746bb307000ull, "nop                           ; fmul rf29, rf12.l, rf7"},
    {71, 0xa4001746bb307000ull, "nop                           ; fmul rf29.l, rf12.l, rf7"},
    {71, 0xe4001746bb307000ull, "nop                           ; fmul rf29.h, rf12.l, rf7"},
    {71, 0x74001746bb307000ull, "nop                           ; fmul rf29, rf12.h, rf7"},
    {71, 0xb4001746bb307000ull, "nop                           ; fmul rf29.l, rf12.h, rf7"},
    {71, 0xf4001746bb307000ull, "nop                           ; fmul rf29.h, rf12.h, rf7"},
    {71, 0x2c001786bb03f000ull, "nop                           ; v8dot rf30, rf0, rf63"},
    {71, 0x380017c6bb160000ull, "nop                           ; ftounorm16 rf31, rf5"},
    {71, 0x38001806bb1e1000ull, "nop                           ; ftosnorm16 rf32, rf7"},
    {71, 0x38001846bb322000ull, "nop                           ; vftounorm8 rf33, rf12"},
    {71, 0x38001886bb023000ull, "nop                           ; vftosnorm8 rf34, rf0"},
    {71, 0x380018c6bb164000ull, "nop                           ; funpackunormlo rf35, rf5"},
    {71, 0x38001906bb1e5000ull, "nop                           ; funpackunormhi rf36, rf7"},
    {71, 0x38001946bb326000ull, "nop                           ; funpacksnormlo rf37, rf12"},
    {71, 0x38001986bb027000ull, "nop                           ; funpacksnormhi rf38, rf0"},
    {71, 0x380019c6bb170000ull, "nop                           ; vftounorm10lo rf39, rf5"},
    {71, 0x38001a06bb1f1000ull, "nop                           ; vftounorm10hi rf40, rf7"},
    {71, 0x38003145b6003000ull, "or quad, rf0, rf0             ; mov quad, rf0"},
    {71, 0x38003186b6003000ull, "or -, rf0, rf0                ; mov -, rf0"},
    {71, 0x380031c7b6003000ull, "or tlb, rf0, rf0              ; mov tlb, rf0"},
    {71, 0x38003208b6003000ull, "or tlbu, rf0, rf0             ; mov tlbu, rf0"},
    {71, 0x38003249b6003000ull, "or unifa, rf0, rf0            ; mov unifa, rf0"},
    {71, 0x380032cbb6003000ull, "or tmud, rf0, rf0             ; mov tmud, rf0"},
    {71, 0x3800330cb6003000ull, "or tmua, rf0, rf0             ; mov tmua, rf0"},
    {71, 0x3800334db6003000ull, "or tmuau, rf0, rf0            ; mov tmuau, rf0"},
    {71, 0x38003410b6003000ull, "or sync, rf0, rf0             ; mov sync, rf0"},
    {71, 0x38003451b6003000ull, "or syncu, rf0, rf0            ; mov syncu, rf0"},
    {71, 0x38003492b6003000ull, "or syncb, rf0, rf0            ; mov syncb, rf0"},
    {71, 0x38003820b6003000ull, "or tmuc, rf0, rf0             ; mov tmuc, rf0"},
    {71, 0x38003861b6003000ull, "or tmus, rf0, rf0             ; mov tmus, rf0"},
    {71, 0x380038a2b6003000ull, "or tmut, rf0, rf0             ; mov tmut, rf0"},
    {71, 0x380038e3b6003000ull, "or tmur, rf0, rf0             ; mov tmur, rf0"},
    {71, 0x38003924b6003000ull, "or tmui, rf0, rf0             ; mov tmui, rf0"},
    {71, 0x38003965b6003000ull, "or tmub, rf0, rf0             ; mov tmub, rf0"},
    {71, 0x380039a6b6003000ull, "or tmudref, rf0, rf0          ; mov tmudref, rf0"},
    {71, 0x380039e7b6003000ull, "or tmuoff, rf0, rf0           ; mov tmuoff, rf0"},
    {71, 0x38003a28b6003000ull, "or tmuscm, rf0, rf0           ; mov tmuscm, rf0"},
    {71, 0x38003a69b6003000ull, "or tmusf, rf0, rf0            ; mov tmusf, rf0"},
    {71, 0x38003aaab6003000ull, "or tmuslod, rf0, rf0          ; mov tmuslod, rf0"},
    {71, 0x38003aebb6003000ull, "or tmuhs, rf0, rf0            ; mov tmuhs, rf0"},
    {71, 0x38003b2cb6003000ull, "or tmuhscm, rf0, rf0          ; mov tmuhscm, rf0"},
    {71, 0x38003b6db6003000ull, "or tmuhsf, rf0, rf0           ; mov tmuhsf, rf0"},
    {71, 0x38003baeb6003000ull, "or tmuhslod, rf0, rf0         ; mov tmuhslod, rf0"},
    {71, 0x0800008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40"},
    {71, 0x0820008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw"},
    {71, 0x0840008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldunif"},
    {71, 0x0860008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; ldunif"},
    {71, 0x0881c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldtmu.rf7"},
    {71, 0x08b2c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; ldtmu.tmud"},
    {71, 0x08c2408138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldtmu.rf9; ldunif"},
    {71, 0x08e2808138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; ldtmu.rf10; ldunif"},
    {71, 0x0902c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldvary.rf11"},
    {71, 0x0932c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; ldvary.tmud"},
    {71, 0x0943408138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldvary.rf13; ldunif"},
    {71, 0x0963808138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; ldvary.rf14; ldunif"},
    {71, 0x0983c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldunifrf.rf15"},
    {71, 0x09b2c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; ldunifrf.tmud"},
    {71, 0x09c0008138a28a28ull, "add rf1, 0x3f800000, rf40     ; sub rf2, rf40, rf40"},
    {71, 0x09e0008138a28a28ull, "add rf1, rf40, 0x3f800000     ; sub rf2, rf40, rf40"},
    {71, 0x0a04c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldtlb.rf19"},
    {71, 0x0a32c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldtlbu.tmud"},
    {71, 0x0a40008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; wrtmuc"},
    {71, 0x0a60008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; wrtmuc"},
    {71, 0x0a85c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldvary.rf23; wrtmuc"},
    {71, 0x0ab2c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; ldvary.tmud; wrtmuc"},
    {71, 0x0ac0008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ucb"},
    {71, 0x0b00008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldunifa"},
    {71, 0x0b32c08138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldunifarf.tmud"},
    {71, 0x0b47408138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; ldtmu.rf29; wrtmuc"},
    {71, 0x0b67808138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, rf40         ; thrsw; ldtmu.rf30; wrtmuc"},
    {71, 0x0bc0008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, 0x3f800000, rf40"},
    {71, 0x0be0008138a28a28ull, "add rf1, rf40, rf40           ; sub rf2, rf40, 0x3f800000"},
    {71, 0x02ffc958ff000000ull, "b  zero_addr+0xffffc958"},
    {71, 0x02ffc958ff001000ull, "b  -13992"},
    {71, 0x02ffc958ff002000ull, "b  lri"},
    {71, 0x02ffc958ff003000ull, "b  rf0"},
    {71, 0x02ffdb92ff20c240ull, "bu.a0p  zero_addr+0xffffdb90, r:unif"},
    {71, 0x02ffdb92ff215240ull, "bu.a0p  -9328, lri"},
    {71, 0x02ffdb92ff21e240ull, "bu.a0p  lri, rf9"},
    {71, 0x02ffdb92ff207240ull, "bu.a0p  rf9, a:unif"},
    {71, 0x02ffedcbff400480ull, "b.na0q  zero_addr+0xffffedc8"},
    {71, 0x02ffedcbff401480ull, "b.na0q  -4664"},
    {71, 0x02ffedcbff402480ull, "b.na0q  lri"},
    {71, 0x02ffedcbff403480ull, "b.na0q  rf18"},
    {71, 0x020000040001c6c0ull, "bu.alla  zero_addr+0x00000000, rf27"},
    {71, 0x02000004000056c0ull, "bu.alla  0, a:unif"},
    {71, 0x020000040000e6c0ull, "bu.alla  lri, r:unif"},
    {71, 0x02000004000176c0ull, "bu.alla  rf27, lri"},
    {71, 0x0200123d00200900ull, "b.anynap  zero_addr+0x00001238"},
    {71, 0x0200123d00201900ull, "b.anynap  4664"},
    {71, 0x0200123d00202900ull, "b.anynap  lri"},
    {71, 0x0200123d00203900ull, "b.anynap  rf36"},
    {71, 0x020024760040cb40ull, "bu.anyaq  zero_addr+0x00002470, r:unif"},
    {71, 0x0200247600415b40ull, "bu.anyaq  9328, lri"},
    {71, 0x020024760041eb40ull, "bu.anyaq  lri, rf45"},
    {71, 0x0200247600407b40ull, "bu.anyaq  rf45, a:unif"},
    {71, 0x020036af00000d80ull, "b.allna  zero_addr+0x000036a8"},
    {71, 0x020036af00001d80ull, "b.allna  13992"},
    {71, 0x020036af00002d80ull, "b.allna  lri"},
    {71, 0x020036af00003d80ull, "b.allna  rf54"},
};

void test_known() {
    int rejected = 0;
    for (const Known& k : kKnown) {
        Instr in;
        EXPECT(decode(k.ver, k.word, in), "v%u %016llx does not decode", k.ver, (unsigned long long)k.word);
        const std::string t = dis(k.ver, in);
        EXPECT(t == k.text, "v%u %016llx: '%s', expected '%s'", k.ver, (unsigned long long)k.word, t.c_str(), k.text);
        uint64_t w = 0;
        const char* err = "";
        if (check(k.ver, in)) {
            ++rejected;
            EXPECT(!encode(k.ver, in, w), "v%u %016llx encoded despite check()", k.ver, (unsigned long long)k.word);
            continue;
        }
        EXPECT(encode(k.ver, in, w, &err) && w == k.word, "v%u %016llx re-encoded %016llx (%s)", k.ver,
               (unsigned long long)k.word, (unsigned long long)w, err);
        // Swapped operands of the commutative pairs must come back in the hardware order
        if (!in.is_branch && (in.add.op == AddOp::kFadd || in.add.op == AddOp::kFaddnf ||
                              in.add.op == AddOp::kFmin || in.add.op == AddOp::kFmax)) {
            Instr s = in;
            std::swap(s.add.a, s.add.b);
            if (k.ver == kVer71 && (s.sig & (sig::kSmimmA | sig::kSmimmB)))
                s.sig ^= sig::kSmimmA | sig::kSmimmB;
            EXPECT(encode(k.ver, s, w) && w == k.word, "v%u %016llx swapped operands", k.ver, (unsigned long long)k.word);
        }
    }
    EXPECT(rejected == 0, "%d known words fail check()", rejected);
    std::printf("known words: %zu, %d semantically rejected\n", sizeof(kKnown) / sizeof(kKnown[0]), rejected);
}

// Fragment shader: one smooth varying (vary * W + C), four TLB colour words, program end;
// texts checked against Mesa, fadd shows the operand order the hardware encoding implies
std::vector<Instr> fs_program(uint32_t ver) {
    const bool v71 = ver == kVer71;
    const uint8_t w_reg = v71 ? 3 : 0, v = v71 ? 4 : 3;
    std::vector<Instr> p;
    Instr ld;
    ld.sig = sig::kLdvary, ld.sig_addr = v;
    p.push_back(ld);
    p.push_back(Instr{});
    Instr mul;
    mul.mul.op = MulOp::kFmul, mul.mul.waddr = v, mul.mul.magic = false;
    if (!set_src(ver, mul, Operand::kMulA, rf(v)) || !set_src(ver, mul, Operand::kMulB, rf(w_reg))) return {};
    p.push_back(mul);
    Instr add;
    add.add.op = AddOp::kFadd, add.add.waddr = v, add.add.magic = false;
    // C coefficient: r5 on 4.2, rf0 on 7.1
    if (!set_src(ver, add, Operand::kAddA, rf(v)) || !set_src(ver, add, Operand::kAddB, v71 ? rf(0) : acc(5))) return {};
    p.push_back(add);
    for (int i = 0; i < 4; ++i) {
        Instr t;
        t.mul.op = MulOp::kMov, t.mul.waddr = waddr::kTlb;
        if (!set_src(ver, t, Operand::kMulA, rf(v))) return {};
        p.push_back(t);
    }
    Instr end;
    end.sig = sig::kThrsw;
    p.push_back(end);
    p.push_back(Instr{});
    p.push_back(Instr{});
    return p;
}

void test_sequences() {
    static const char* const text42[] = {
        "nop                           ; nop                         ; ldvary.rf3",
        "nop                           ; nop",
        "nop                           ; fmul rf3, rf3, rf0",
        "fadd rf3, r5, rf3             ; nop",
        "nop                           ; mov tlb, rf3",
        "nop                           ; mov tlb, rf3",
        "nop                           ; mov tlb, rf3",
        "nop                           ; mov tlb, rf3",
        "nop                           ; nop                         ; thrsw",
        "nop                           ; nop",
        "nop                           ; nop",
    };
    static const char* const text71[] = {
        "nop                           ; nop                         ; ldvary.rf4",
        "nop                           ; nop",
        "nop                           ; fmul rf4, rf4, rf3",
        "fadd rf4, rf0, rf4            ; nop",
        "nop                           ; mov tlb, rf4",
        "nop                           ; mov tlb, rf4",
        "nop                           ; mov tlb, rf4",
        "nop                           ; mov tlb, rf4",
        "nop                           ; nop                         ; thrsw",
        "nop                           ; nop",
        "nop                           ; nop",
    };
    static const uint64_t words42[] = {
        0x3d00f186bb800000ull, 0x3c003186bb800000ull, 0x540010c6bbf800c0ull, 0x3c002183058350c0ull,
        0x3c0031c6bbf800c0ull, 0x3c0031c6bbf800c0ull, 0x3c0031c6bbf800c0ull, 0x3c0031c6bbf800c0ull,
        0x3c203186bb800000ull, 0x3c003186bb800000ull, 0x3c003186bb800000ull,
    };
    static const uint64_t words71[] = {
        0x39013186bb03f000ull, 0x38003186bb03f000ull, 0x54001106bb103000ull, 0x380021840503f004ull,
        0x380031c6bb103000ull, 0x380031c6bb103000ull, 0x380031c6bb103000ull, 0x380031c6bb103000ull,
        0x38203186bb03f000ull, 0x38003186bb03f000ull, 0x38003186bb03f000ull,
    };
    for (uint32_t ver : kVers) {
        const std::vector<Instr> p = fs_program(ver);
        EXPECT(p.size() == 11, "v%u program build", ver);
        const char* const* text = ver == kVer42 ? text42 : text71;
        const uint64_t* words = ver == kVer42 ? words42 : words71;
        std::vector<uint64_t> mem(p.size());
        for (size_t i = 0; i < p.size(); ++i) {
            uint64_t w = 0;
            const char* err = "";
            EXPECT(encode(ver, p[i], w, &err), "v%u instr %zu: %s", ver, i, err);
            EXPECT(w == words[i], "v%u instr %zu: %016llx, expected %016llx", ver, i, (unsigned long long)w,
                   (unsigned long long)words[i]);
            EXPECT(dis(ver, w) == text[i], "v%u instr %zu: '%s'", ver, i, dis(ver, w).c_str());
            store(&mem[i], w);
            EXPECT(load(&mem[i]) == w, "store/load");
            const uint8_t* b = reinterpret_cast<const uint8_t*>(&mem[i]);
            EXPECT(b[0] == uint8_t(w) && b[7] == uint8_t(w >> 56), "little-endian layout");
        }
    }
}

// Every decodable word must re-encode to itself (branches ignore bits 23, 20:18, 5:0 and bdu without ub)
void test_random(size_t n) {
    std::mt19937_64 rng(0x5eed);
    for (uint32_t ver : kVers) {
        size_t dec = 0, enc = 0, semantic = 0;
        for (size_t i = 0; i < n; ++i) {
            uint64_t w = rng();
            if (i & 1) w &= ~(0x3full << 58) | (uint64_t(rng() % 2 ? 0 : 1) << 58);  // more branches
            Instr in;
            if (!decode(ver, w, in)) continue;
            ++dec;
            dis(ver, in);
            if (check(ver, in)) {
                uint64_t e;
                EXPECT(!encode(ver, in, e), "v%u %016llx: check failed but encoded", ver, (unsigned long long)w);
                ++semantic;
                continue;
            }
            uint64_t e = 0, mask = ~0ull;
            if (in.is_branch) mask = ~((1ull << 23) | (7ull << 18) | 0x3full | (in.br.ub ? 0 : 7ull << 15));
            const char* err = "";
            const bool ok = encode(ver, in, e, &err);
            EXPECT(ok && e == (w & mask), "v%u %016llx (%s) -> %016llx %s", ver, (unsigned long long)w,
                   dis(ver, in).c_str(), (unsigned long long)e, ok ? "" : err);
            enc += ok;
        }
        std::printf("v%u random: %zu words, %zu decode, %zu re-encode exactly, %zu fail check()\n", ver, n, dec,
                    enc, semantic);
    }
}

void test_disasm_buffer() {
    char b[8];
    const size_t n = disasm(kVer42, 0x3c003186bb800000ull, b, sizeof(b));
    EXPECT(n == 35 && std::strlen(b) == 7 && std::memcmp(b, "nop    ", 7) == 0, "truncation n=%zu '%s'", n, b);
    EXPECT(disasm(kVer42, 0x3c003186bb800000ull, nullptr, 0) == 35, "length query");
    EXPECT(dis(kVer42, 0x0000000000000000ull) == "invalid 0x0000000000000000", "invalid word '%s'",
           dis(kVer42, 0ull).c_str());
}

// Instructions covering each op, modifier, signal and branch form for the known-word list
void gen_known() {
    std::vector<std::pair<uint32_t, Instr>> v;
    for (uint32_t ver : kVers) {
        for (uint32_t o = 0; o < uint32_t(AddOp::kCount); ++o) {
            bool first = true;
            for (Unpack ua : kAllUnpack)
                for (Pack p : kAllPack) {
                    Instr in;
                    in.add.op = AddOp(o), in.add.waddr = uint8_t(10 + o % 40), in.add.magic = false;
                    set_operands(ver, in, int(o % 4), false);
                    in.add.a.unpack = ua, in.add.pack = p;
                    if (ua != Unpack::kNone && !(o % 3)) in.add.b.unpack = ua;
                    uint64_t w;
                    if (!encode(ver, in, w)) continue;
                    if (!first && ua == Unpack::kNone && p == Pack::kNone) continue;
                    v.push_back({ver, in});
                    first = false;
                }
        }
        for (uint32_t o = 0; o < uint32_t(MulOp::kCount); ++o)
            for (Unpack ua : kAllUnpack)
                for (Pack p : kAllPack) {
                    Instr in;
                    in.mul.op = MulOp(o), in.mul.waddr = uint8_t(20 + o), in.mul.magic = false;
                    set_operands(ver, in, int(o % 4), true);
                    in.mul.a.unpack = ua, in.mul.pack = p;
                    uint64_t w;
                    if (encode(ver, in, w)) v.push_back({ver, in});
                }
        for (uint32_t m = 0; m < 64; ++m) {
            Instr in;
            in.add.op = AddOp::kOr, in.add.waddr = uint8_t(m), in.mul.op = MulOp::kMov, in.mul.waddr = uint8_t(m);
            if (ver == kVer42) in.add.a.mux = in.add.b.mux = in.mul.a.mux = Mux::kA, in.raddr_a = 1;
            uint64_t w;
            if (encode(ver, in, w)) v.push_back({ver, in});
        }
        for (uint32_t code = 0; code < 32; ++code) {
            Instr d;
            const uint64_t base = ver == kVer42 ? 0x3c003186bb800000ull : 0x38003186bb03f000ull;
            if (!decode(ver, base | uint64_t(code) << 53, d)) continue;
            Instr in;
            in.sig = d.sig, in.sig_addr = uint8_t(code + 3), in.sig_magic = code % 4 == 1;
            if (in.sig_magic) in.sig_addr = ver == kVer42 ? waddr::kR4 : waddr::kTmud;
            in.add.op = AddOp::kAdd, in.add.waddr = 1, in.add.magic = false;
            in.mul.op = MulOp::kSub, in.mul.waddr = 2, in.mul.magic = false;
            if (ver == kVer42) in.add.b.mux = Mux::kB, in.raddr_b = 40;
            else in.add.a.raddr = in.add.b.raddr = in.mul.a.raddr = in.mul.b.raddr = 40;
            uint64_t w;
            if (encode(ver, in, w)) v.push_back({ver, in});
        }
        for (int c = 0; c < 7; ++c)
            for (int bdi = 0; bdi < 4; ++bdi) {
                Instr in;
                in.is_branch = true, in.br.cond = BranchCond(c), in.br.msfign = Msfign(c % 3);
                in.br.bdi = BranchDest(bdi), in.br.ub = c & 1, in.br.bdu = BranchDest((bdi + c) & 3);
                in.br.raddr_a = uint8_t(c * 9), in.br.offset = (c - 3) * 0x1238;
                v.push_back({ver, in});
            }
    }
    for (auto& [ver, in] : v) {
        uint64_t w;
        if (!encode(ver, in, w)) continue;
        std::printf("    {%u, 0x%016llxull, \"%s\"},\n", ver, (unsigned long long)w, dis(ver, w).c_str());
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "--gen-known")) {
        gen_known();
        return 0;
    }
    if (argc > 1 && !std::strcmp(argv[1], "--dump-known")) {
        for (const Known& k : kKnown) std::printf("%u %016llx %s\n", k.ver, (unsigned long long)k.word, k.text);
        return 0;
    }
    const size_t n = argc > 1 ? size_t(std::strtoull(argv[1], nullptr, 0)) : 2000000;
    test_add_ops();
    test_mul_ops();
    test_signals();
    test_flags();
    test_small_imm();
    test_branches();
    test_set_src();
    test_known();
    test_sequences();
    test_disasm_buffer();
    test_random(n);
    std::printf(failures ? "qpu_test: %d failures\n" : "qpu_test: all passed\n", failures);
    return failures ? 1 : 0;
}
