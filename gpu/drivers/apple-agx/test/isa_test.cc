// Host test of the AGX instruction encoder: hand-assembled encodings and execution on the independent interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "drivers/apple-agx/isa.h"
#include "agx_sim.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx::isa;

static int g_fail = 0, g_pass = 0;

static void expect_bytes(const char* name, void (*fn)(Emitter&), std::vector<uint8_t> want) {
    gpu::Vec<uint8_t> out;
    Emitter e(out);
    fn(e);
    bool ok = out.size() == want.size();
    for (size_t i = 0; ok && i < want.size(); ++i) ok = out[i] == want[i];
    if (ok) { ++g_pass; return; }
    ++g_fail;
    std::printf("FAIL %s: got", name);
    for (size_t i = 0; i < out.size(); ++i) std::printf(" %02x", out[i]);
    std::printf(", want");
    for (uint8_t b : want) std::printf(" %02x", b);
    std::printf("\n");
}

static void check(const char* name, bool ok) {
    if (ok) ++g_pass;
    else ++g_fail, std::printf("FAIL %s\n", name);
}

// Encodings worked out by hand from the field tables of applegpu.py (see the line references in isa.cc)
static void test_encodings() {
    expect_bytes("stop", [](Emitter& e) { e.stop(); }, {0x88, 0x00});
    expect_bytes("trap", [](Emitter& e) { e.trap(); }, {0x08, 0x00});
    expect_bytes("wait 1", [](Emitter& e) { e.wait(1); }, {0x38, 0x01});
    expect_bytes("mov_imm r0l", [](Emitter& e) { e.mov_imm(d16(0), 0x1234); }, {0x62, 0x00, 0x34, 0x12});
    expect_bytes("mov_imm r3", [](Emitter& e) { e.mov_imm(d32(3), 0xdeadbeef); }, {0x62, 0x0d, 0xef, 0xbe, 0xad, 0xde});
    expect_bytes("mov_imm r40", [](Emitter& e) { e.mov_imm(d32(40), 1); }, {0x62, 0xa1, 0x01, 0x00, 0x00, 0x00, 0x00, 0x10});
    expect_bytes("fadd", [](Emitter& e) { e.fadd(d32(1), r32(2), r32(3)); }, {0x2a, 0x85, 0x44, 0x62, 0x24, 0x00});
    expect_bytes("fadd neg sat", [](Emitter& e) { e.fadd(d32(1), fneg(r32(2)), imm8(0x30), true); },
                 {0x6a, 0x85, 0x44, 0x0a, 0x03, 0x00});
    expect_bytes("iadd imm", [](Emitter& e) { e.iadd(d32(1), r32(2), imm8(5)); }, {0x0e, 0x05, 0x44, 0x52, 0x00, 0x00, 0x00, 0x00});
    expect_bytes("pop_exec 1", [](Emitter& e) { e.pop_exec(1); }, {0x52, 0x0e, 0x00, 0x00, 0x00, 0x00});
    expect_bytes("jmp_exec_any", [](Emitter& e) { size_t at = e.jmp_exec_any(); e.patch_branch(at, 16); },
                 {0x00, 0xc0, 0x10, 0x00, 0x00, 0x00});
    expect_bytes("if_icmp", [](Emitter& e) { e.if_icmp(inv(ICond::kUeq), r32(1), imm8(0), 1); },
                 {0x52, 0x09, 0x42, 0x02, 0x00, 0x00});
    expect_bytes("st_var final", [](Emitter& e) { e.st_var(2, 4, true); }, {0x91, 0x08, 0x84, 0x80});
    // agx_pack.c ST_TILE with D = r2 (32-bit), format i32, mask 0xf: 0x09 | D << 7 | 2 << 24 | 0xf << 36 | 0x0380FC << 40
    expect_bytes("st_tile", [](Emitter& e) { e.st_tile(MemFmt::kI32, 0xf, r32(2), 0); },
                 {0x09, 0x09, 0x00, 0x02, 0xf0, 0xfc, 0x80, 0x03});
    // applegpu.py:4517 S: value 42 (6) + 56 (2), type 22: 0 immediate, 1 16-bit register; loads set bit 35
    expect_bytes("st_tile sample 0", [](Emitter& e) { e.st_tile(MemFmt::kI32, 0xf, r32(2), 0, imm8(1)); },
                 {0x09, 0x09, 0x00, 0x02, 0xf0, 0x04, 0x80, 0x00});
    expect_bytes("ld_tile samples r5l", [](Emitter& e) { e.ld_tile(MemFmt::kI32, 0xf, d32(2), 0, r16(10)); },
                 {0x49, 0x09, 0x40, 0x02, 0xf8, 0x28, 0x80, 0x00});
    // applegpu.py:6021: targets 9 (6) + 24 (2), immediate bit 8; live 16 (6) + 26 (2), immediate bit 23
    expect_bytes("sample_mask r3l, 0", [](Emitter& e) { e.sample_mask(r16(6), imm8(0)); }, {0xc1, 0x0c, 0x80, 0x00});
    expect_bytes("sample_mask 0xff, 0xff", [](Emitter& e) { e.sample_mask(0xff, 0xff); }, {0xc1, 0x7f, 0xbf, 0x0f});
    // applegpu.py:5685 atomic: op 6..9, R 10 + 40 with Rt 47, A 16 + 36 with At 27, O 20 + 32 + 56 with Ot 24 / Ou 25,
    // g 30, S 48; constants 26, 31, 44, 46 as agx_opcodes.py:311-314; checked with applegpu's disassembler
    expect_bytes("atomic add ret", [](Emitter& e) { e.atomic(AtomicOp::kAdd, r32(1), u64(4), r32(3), false, r32(4), 1); },
                 {0x15, 0x08, 0x68, 0xcc, 0x00, 0xd0, 0x08, 0x00});
    expect_bytes("atomic cmpxchg", [](Emitter& e) { e.atomic(AtomicOp::kCmpXchg, r32(2), r64(10), r32(40), true, r32(6), 0); },
                 {0xd5, 0x10, 0x04, 0x86, 0x15, 0xd0, 0x0c, 0x00});
    expect_bytes("atomic umax noret imm", [](Emitter& e) { e.atomic(AtomicOp::kUMax, Src{}, u64(100), imm16(-3), false, r32(5), 0); },
                 {0x95, 0x01, 0xd8, 0x8d, 0xcf, 0x50, 0x0a, 0xff});
    expect_bytes("memory_barrier", [](Emitter& e) { e.memory_barrier(1, 2, 9); }, {0xf5, 0x96});
    expect_bytes("image_barrier_4", [](Emitter& e) { e.memory_barrier(3, 1, 10); }, {0xf5, 0xad});
    // applegpu.py:5894 image_write: R 9 + 56, C 16 + 58, D 24 + 60 (Dt 31), T 32 + 62, dim 40 + 55, 9 at 43, u1 23, L 15
    expect_bytes("image_write 2d", [](Emitter& e) { e.image_write(r32(4), r32(8), 0, 5, TexDim::k2D); },
                 {0xf1, 0x11, 0x90, 0x80, 0x05, 0x4a});
    expect_bytes("image_write array high regs", [](Emitter& e) { e.image_write(r32(40), r32(36), 0, 33, TexDim::k2DArray); },
                 {0xf1, 0xa1, 0x88, 0x80, 0x21, 0x4b, 0x00, 0x05});
    expect_bytes("threadgroup_barrier", [](Emitter& e) { e.threadgroup_barrier(); }, {0x68, 0x00});
    // applegpu.py:5289-5320, 5712-5735 threadgroup_load / store / atomic; decoded by applegpu as written
    expect_bytes("local_load xyzw", [](Emitter& e) { e.local_load(0xf, r32(4), r16(20), imm16(0)); },
                 {0x69, 0x91, 0x14, 0x02, 0xf4, 0x00, 0x00, 0x00});
    expect_bytes("local_load register index", [](Emitter& e) { e.local_load(0x1, r32(40), r16(150), r16(7)); },
                 {0x69, 0xa1, 0x16, 0x72, 0x10, 0x00, 0x00, 0x18});
    expect_bytes("local_store xy", [](Emitter& e) { e.local_store(0x3, r32(6), r16(9), imm16(0)); },
                 {0x29, 0x99, 0x09, 0x02, 0x34, 0x00, 0x00, 0x00});
    expect_bytes("local_store immediate base", [](Emitter& e) { e.local_store(0x1, r32(100), imm16(0), imm16(0x1234)); },
                 {0x29, 0x91, 0x80, 0x42, 0x17, 0x00, 0x48, 0x30});
    expect_bytes("local_atomic add", [](Emitter& e) { e.local_atomic(AtomicOp::kAdd, r32(2), r16(8), imm16(0), r32(5)); },
                 {0x19, 0x89, 0x08, 0x00, 0x54, 0x80, 0x00, 0x00, 0x0a, 0x00});
    expect_bytes("local_atomic cmpxchg no return", [](Emitter& e) { e.local_atomic(AtomicOp::kCmpXchg, Src{}, r16(200), imm16(0), r32(90)); },
                 {0x19, 0x80, 0x08, 0x03, 0x14, 0x80, 0x00, 0x0c, 0xb4, 0x00});
    expect_bytes("local_atomic uniform base", [](Emitter& e) { e.local_atomic(AtomicOp::kUMax, r32(70), u32(130), imm16(0), r32(3)); },
                 {0x19, 0x99, 0xc4, 0x06, 0x54, 0x80, 0x00, 0x20, 0x06, 0x00});
    expect_bytes("uniform src", [](Emitter& e) { e.fmul(d32(0), u32(130), r16(3)); },
                 {0x1a, 0x81, 0xc4, 0x31, 0x04, 0x00});
    // applegpu.py:5815 image_write_block: F 8 + Fx 64..66, R 9..14 + 56, L 15, D imm (31) 0, T 32..37, n 40..42 + 55,
    // q1 43..46 = 9, q2 67 = 1; unorm8 (4), PBE 1, offset in r3 (half 6), 2D
    expect_bytes("block_image_store", [](Emitter& e) { e.block_image_store(MemFmt::kU8Norm, 1, 3, TexDim::k2D); },
                 {0xb1, 0x8c, 0x00, 0x80, 0x01, 0x4a, 0x00, 0x00, 0x0a, 0x00});
    // i32 (2), PBE 7, r40 (half 80: 16 and 1 << 6), 2D multisampled
    expect_bytes("block_image_store ms", [](Emitter& e) { e.block_image_store(MemFmt::kI32, 7, 40, TexDim::k2DMs); },
                 {0xb1, 0xa0, 0x00, 0x80, 0x07, 0x4c, 0x00, 0x01, 0x09, 0x00});
    // agx_pack.c:1017-1030: layer at half 70 (6 at 16, 1 at 58), i32, PBE 2, r1, 2D array, then 2D multisampled array
    expect_bytes("block_image_store array", [](Emitter& e) { e.block_image_store(MemFmt::kI32, 2, 1, TexDim::k2DArray, 70); },
                 {0xb1, 0x84, 0x06, 0x80, 0x02, 0x4b, 0x00, 0x04, 0x09, 0x00});
    expect_bytes("block_image_store ms array", [](Emitter& e) { e.block_image_store(MemFmt::kI32, 2, 1, TexDim::k2DMsArray, 5); },
                 {0xb1, 0x84, 0x05, 0x80, 0x02, 0x48, 0x80, 0x00, 0x09, 0x00});
    // agx_pack.c:1140-1150 with R = register half, O = byte offset, F i32, L set
    expect_bytes("stack_store", [](Emitter& e) { e.stack_store(MemFmt::kI32, 0x1, r32(3), 0x124); },
                 {0xb5, 0x1a, 0x40, 0x05, 0x02, 0xc0, 0x12, 0x01});
    expect_bytes("stack_load", [](Emitter& e) { e.stack_load(MemFmt::kI32, 0x3, d32(40), 8, 1); },
                 {0x35, 0x42, 0x80, 0x45, 0x00, 0xc1, 0x32, 0x00});
    expect_bytes("stack_adjust", [](Emitter& e) { e.stack_adjust(14); }, {0xb5, 0x00, 0xe1, 0x05, 0x20, 0x80, 0x00, 0x00});
}

static agxsim::Machine run(const gpu::Vec<uint8_t>& code, agxsim::Machine m) {
    std::vector<uint8_t> c(code.data(), code.data() + code.size());
    m.run(c);
    return m;
}

static void finish(Emitter& e) {
    e.stop();
    for (int i = 0; i < 8; ++i) e.trap();
}

static void test_alu() {
    using agxsim::f;
    using agxsim::u;
    gpu::Vec<uint8_t> code;
    Emitter e(code);
    e.mov_imm(d32(1), u(1.5f));
    e.mov_imm(d32(2), u(-2.25f));
    e.fadd(d32(3), r32(1), r32(2));                       // -0.75
    e.fmul(d32(4), r32(1), fabs(r32(2)));                 // 3.375
    e.fmadd(d32(5), r32(1), r32(2), imm8(0x30));          // -2.375
    e.fadd(d32(6), r32(2), imm8(0x00), true);             // 0
    e.funop(FUnop::kFloor, d32(7), r32(2));               // -3
    e.funop(FUnop::kRcp, d32(8), imm8(0x50));             // 0.25
    e.mov_imm(d32(9), 0xfffffff0u);
    e.iadd(d32(10), r32(9), imm8(0x20));                  // 0x10
    e.iadd(d32(11), r32(9), imm8(3), true, 2);            // -16 - 12
    e.imadd(d32(12), r32(9), imm8(3), imm8(1));           // -47
    e.imadd(d64(14), r32(9), r32(9), imm8(0));            // 0xfffffff0^2 zero extended
    e.bitop(0x6, d32(16), r32(9), imm8(0xff));            // xor
    e.mov_imm(d32(17), 0x12345678u);
    e.bfi(d32(18), imm8(0), r32(17), imm8(8));            // << 8
    e.bfeil(d32(19), imm8(0), r32(17), imm8(4));          // >> 4
    e.asr(d32(20), r32(9), imm8(2));                      // -4
    e.convert(Conv::kS32ToF, d32(21), r32(9), Round::kRte); // -16.0
    e.convert(Conv::kFToU32, d32(22), r32(1), Round::kRtz); // 1
    e.icmpsel(ICond::kSlt, d32(23), r32(9), imm8(0), imm8(7), imm8(9)); // 7
    e.icmpsel(ICond::kUlt, d32(24), r32(9), imm8(0), imm8(7), imm8(9)); // 9
    e.fcmpsel(FCond::kLt, d32(25), r32(2), r32(1), r32(1), r32(2));     // 1.5
    e.fcmpsel(inv(FCond::kLt), d32(26), r32(2), r32(1), r32(1), r32(2)); // -2.25
    e.get_sr(d32(27), Sr::kThreadPosInGridX);
    finish(e);
    agxsim::Machine m;
    m.lanes = 4;
    for (uint32_t l = 0; l < 4; ++l) m.sr_pos[0][l] = 100 + l;
    m = run(code, m);
    check("alu runs", m.err.empty());
    if (!m.err.empty()) std::printf("  %s\n", m.err.c_str());
    check("fadd", f(m.g32(6, 0)) == -0.75f);
    check("fmul abs", f(m.g32(8, 1)) == 3.375f);
    check("fmadd imm", f(m.g32(10, 2)) == -2.375f);
    check("sat", f(m.g32(12, 3)) == 0.0f);
    check("floor", f(m.g32(14, 0)) == -3.0f);
    check("rcp", f(m.g32(16, 0)) == 0.25f);
    check("iadd", m.g32(20, 0) == 0x10);
    check("isub shift", static_cast<int32_t>(m.g32(22, 0)) == -28);
    check("imadd", static_cast<int32_t>(m.g32(24, 0)) == -47);
    const uint64_t sq = 0xfffffff0ull * 0xfffffff0ull;
    check("imadd 64", m.g32(28, 0) == static_cast<uint32_t>(sq) && m.g32(30, 0) == static_cast<uint32_t>(sq >> 32));
    check("xor", m.g32(32, 0) == 0xffffff0fu);
    check("bfi", m.g32(36, 0) == 0x34567800u);
    check("bfeil", m.g32(38, 0) == 0x01234567u);
    check("asr", static_cast<int32_t>(m.g32(40, 0)) == -4);
    check("s32 to f", f(m.g32(42, 0)) == -16.0f);
    check("f to u32", m.g32(44, 0) == 1);
    check("icmpsel slt", m.g32(46, 0) == 7);
    check("icmpsel ult", m.g32(48, 0) == 9);
    check("fcmpsel", f(m.g32(50, 0)) == 1.5f);
    check("fcmpsel inv", f(m.g32(52, 0)) == -2.25f);
    check("get_sr", m.g32(54, 3) == 103);
}

// if / else / loop with break through the r0l stack, per-lane values
static void test_control_flow() {
    gpu::Vec<uint8_t> code;
    Emitter e(code);
    e.mov_imm(d16(0), 0);
    e.get_sr(d32(1), Sr::kThreadPosInGridX); // lane id
    e.mov_imm(d32(2), 0);
    e.if_icmp(ICond::kUlt, r32(1), imm8(2), 1);
    e.mov_imm(d32(2), 10);
    e.else_icmp(ICond::kUeq, imm8(0), imm8(0), 1);
    e.mov_imm(d32(2), 20);
    e.pop_exec(1);
    // loop: r3 counts up to the lane id
    e.mov_imm(d32(3), 0);
    e.if_fcmp(FCond::kEq, imm8(0), imm8(0), 2);
    const size_t top = e.pos();
    e.if_icmp(ICond::kUeq, r32(3), r32(1), 1);
    e.mov_imm(d16(0), 3); // break: one if inside the loop, + 2
    e.pop_exec(0);
    e.pop_exec(1);
    e.iadd(d32(3), r32(3), imm8(1));
    e.while_icmp(ICond::kUeq, imm8(0), imm8(0), 2);
    const size_t j = e.jmp_exec_any();
    e.patch_branch(j, top);
    e.pop_exec(2);
    e.iadd(d32(4), r32(2), r32(3));
    finish(e);
    agxsim::Machine m;
    m.lanes = 4;
    for (uint32_t l = 0; l < 4; ++l) m.sr_pos[0][l] = l;
    m = run(code, m);
    check("cf runs", m.err.empty());
    if (!m.err.empty()) std::printf("  %s\n", m.err.c_str());
    for (uint32_t l = 0; l < 4; ++l) check("cf result", m.g32(8, l) == (l < 2 ? 10u : 20u) + l);
    check("cf mask restored", m.exec == 0xf);
}

static void test_memory() {
    gpu::Vec<uint8_t> code;
    Emitter e(code);
    e.get_sr(d32(1), Sr::kThreadPosInGridX);
    e.device_load(MemFmt::kI32, 0x5, r32(4), u64(0), r32(1), true, 1, 0); // element (lane << 1) + {0, 2}
    e.wait(0);
    e.iadd(d32(6), r32(4), r32(5));
    e.device_store(MemFmt::kI16, 0x1, r32(6), u64(2), r32(1), true, 0, 0);
    e.device_load(MemFmt::kU8Norm, 0x1, r32(7), u64(0), imm16(-1), false, 0, 1);
    e.wait(1);
    finish(e);
    agxsim::Machine m;
    m.lanes = 4;
    for (uint32_t l = 0; l < 4; ++l) m.sr_pos[0][l] = l;
    std::vector<uint8_t> a(64), b(8);
    for (uint32_t i = 0; i < 16; ++i) a[4 * i] = static_cast<uint8_t>(i);
    m.mem[0x10004] = a;
    m.mem[0x20000] = b;
    m.mem[0x10000] = {0, 0, 0, 0xff};
    m.ureg[0] = 0x0004, m.ureg[1] = 1, m.ureg[2] = 0, m.ureg[3] = 0;
    m.ureg[4] = 0x0000, m.ureg[5] = 2, m.ureg[6] = 0, m.ureg[7] = 0;
    m = run(code, m);
    check("mem runs", m.err.empty());
    if (!m.err.empty()) std::printf("  %s\n", m.err.c_str());
    for (uint32_t l = 0; l < 4; ++l) {
        // register 4: element 2l, register 5: element 2l + 2
        check("device_load mask", m.g32(8, l) == 2 * l && m.g32(10, l) == 2 * l + 2);
        check("device_store i16", m.mem[0x20000][2 * l] == 4 * l + 2);
        check("unorm8 negative offset", agxsim::f(m.g32(14, l)) == 1.0f);
    }
    // reading a loaded register before its wait is reported
    gpu::Vec<uint8_t> bad;
    Emitter eb(bad);
    eb.device_load(MemFmt::kI32, 0x1, r32(4), u64(0), imm16(0), false, 0, 0);
    eb.iadd(d32(6), r32(4), imm8(1));
    finish(eb);
    agxsim::Machine mb;
    mb.mem[0x10004] = a;
    mb.ureg[0] = 0x0004, mb.ureg[1] = 1;
    mb = run(bad, mb);
    check("missing wait detected", !mb.err.empty());

    // spill and fill through the stack: per-lane values survive, accesses past the reserved size fault
    gpu::Vec<uint8_t> sc;
    Emitter es(sc);
    es.stack_adjust(4);
    es.get_sr(d32(2), Sr::kThreadPosInGridX);
    es.iadd(d32(3), r32(2), imm8(7));
    es.stack_store(MemFmt::kI32, 0x3, r32(2), 4);
    es.mov_imm(d32(2), 0), es.mov_imm(d32(3), 0);
    es.stack_load(MemFmt::kI32, 0x3, d32(4), 4, 0);
    es.wait(0);
    finish(es);
    agxsim::Machine ms;
    ms.lanes = 4;
    for (uint32_t l = 0; l < 4; ++l) ms.sr_pos[0][l] = 10 * l;
    ms = run(sc, ms);
    check("stack runs", ms.err.empty());
    if (!ms.err.empty()) std::printf("  %s\n", ms.err.c_str());
    for (uint32_t l = 0; l < 4; ++l) check("stack round trip", ms.g32(8, l) == 10 * l && ms.g32(10, l) == 10 * l + 7);
    gpu::Vec<uint8_t> so;
    Emitter eo(so);
    eo.stack_adjust(2);
    eo.stack_store(MemFmt::kI32, 0x1, r32(2), 8);
    finish(eo);
    agxsim::Machine mo;
    mo = run(so, mo);
    check("stack overflow detected", !mo.err.empty());
}

static void test_float_imm() {
    uint8_t v = 0;
    check("imm 1.0", float_imm8(1.0f, v) && v == 0x30);
    check("imm 0.5", float_imm8(0.5f, v) && v == 0x20);
    check("imm -0.0", float_imm8(-0.0f, v) && v == 0x80);
    check("imm 0", float_imm8(0.0f, v) && v == 0x00);
    check("imm 4.0", float_imm8(4.0f, v) && v == 0x50);
    check("imm 0.1 rejected", !float_imm8(0.1f, v));
    for (uint32_t i = 0; i < 256; ++i) {
        uint8_t w = 0;
        if (!float_imm8(agxsim::decode_float_imm(i), w) || w != i) { check("imm round trip", false); return; }
    }
    check("imm round trip", true);
}

int main() {
    test_encodings();
    test_float_imm();
    test_alu();
    test_control_flow();
    test_memory();
    std::printf("isa_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
