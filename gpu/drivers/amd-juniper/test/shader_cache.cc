// Compare cached and fresh Juniper binaries without executing GPU commands.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/programmable.h"
#include "drivers/amd-rdna/test/host_alloc.h"
#include <cassert>
#include <cstring>

struct Commands {
    struct {
        uint32_t pixels[32]{};
        uint64_t vram_bytes = sizeof(pixels), vram_heap_start = 16;
    } d;
    uint32_t point = 0;
    void set(unsigned reg, unsigned value) {
        if (reg == 0x2881c) point = value;
    }
    void resource(unsigned, const uint32_t*) {}
};

int main() {
    using namespace gpu::shader;
    using namespace fb::juniper;
    Inst move{};
    move.op = Op::kMov;
    move.dst = rdst(1, 3);
    move.src[0] = rsrc(1, swz(1, 0, 2, 3));
    assert(vliw::StageCode::lane_hazard(move));
    move.dst.mask = 2;
    assert(!vliw::StageCode::lane_hazard(move));
    move.dst.mask = 15;
    move.src[0] = rsrc(1);
    assert(!vliw::StageCode::lane_hazard(move));
    move.src[0] = rsrc(1, swz_rep(0));
    assert(vliw::StageCode::lane_hazard(move));
    move.src[0] = rsrc(2, swz_rep(0));
    assert(!vliw::StageCode::lane_hazard(move));
    static ShaderCache cache{};
    static gpu::pipe::State st;
    static uint32_t actual[16384], expected[16384];
    Commands cmd;
    Module vs, ps;
    vs.input(Sem::kGeneric);
    vs.output(Sem::kPosition);
    vs.output(Sem::kPointSize);
    vs.cbuf(0, 1);
    vs.emit(Op::kAdd, odst(0), isrc(0), csrc(0, 0));
    vs.emit(Op::kMad, odst(0), isrc(0), csrc(0, 0), csrc(0, 0));
    vs.emit(Op::kDp3, odst(1, 1), isrc(0), csrc(0, 0));
    ps.stage = Stage::kFragment;
    ps.output(Sem::kColor);
    ps.cbuf(2, 3);
    ps.temp(3);
    // Canonical bounded loop with a UBO trip count.
    const auto zero = msrc(ps.imm_u(0, 0, 0, 0)), one = msrc(ps.imm_u(1, 1, 1, 1));
    ps.emit(Op::kMov, rdst(0, 1), zero);
    ps.emit(Op::kMov, rdst(1, 1), one);
    ps.emit(Op::kLoop);
    ps.emit(Op::kIf, {}, rsrc(1));
    ps.emit(Op::kElse);
    ps.emit(Op::kIAdd, rdst(0, 1), rsrc(0), one);
    ps.emit(Op::kEndIf);
    ps.emit(Op::kMov, rdst(1, 1), zero);
    ps.emit(Op::kULt, rdst(2, 1), rsrc(0), csrc(2, 2));
    ps.emit(Op::kIf, {}, rsrc(2));
    ps.emit(Op::kElse);
    ps.emit(Op::kBreak);
    ps.emit(Op::kEndIf);
    ps.emit(Op::kEndLoop);
    ps.emit(Op::kAdd, odst(0), neg(abs(csrc(2, 0))), csrc(2, 1));
    st.vs_ir = &vs;
    st.fs_ir = &ps;
    uint32_t values[4] = {0, 0x3f800000, 0, 0};
    st.cb[0][0] = {reinterpret_cast<uint8_t*>(values), {}, 16};
    st.cb[1][2] = {nullptr, {16, 48}, 48};
    // Group three ALU lanes with three literal words and a padding word.
    // At a clause boundary the entire group must move to the next clause.
    vliw::StageCode code{actual, vs, st.cb[0], nullptr, 0, 0};
    code.at += 124;
    Inst add{};
    add.op = Op::kAdd;
    add.dst = odst(0, 0xb);
    add.src[0] = isrc(0);
    add.src[1] = csrc(0, 0);
    values[3] = 0x40400000;
    assert(code.vector_op(add, 2));
    assert(code.cf == 1 && code.start == 380 && code.at == 385);
    const auto word = [&](unsigned i) { return abi::le32_to_cpu(actual[760+i]); };
    assert(!(word(0) >> 31) && !(word(2) >> 31) && (word(4) >> 31));
    assert((word(5) >> 29 & 3) == 3 && (word(4) >> 23 & 3) == 2);
    assert(word(6) == 0 && word(7) == values[1] && word(8) == values[3] && word(9) == 0);
    add.src[0] = csrc(0, 0);
    assert(!code.vector_op(add, 2) && code.at == 385);
    // A masked MAD with an aliased, swizzled addend still uses two
    // independently rounded groups. Clamp only the output of the add.
    Inst mad{};
    mad.op = Op::kMad;
    mad.exact = true;
    mad.dst = odst(0, 7);
    mad.dst.sat = true;
    mad.src[0] = mad.src[1] = isrc(0);
    mad.src[2] = rsrc(0, swz(2, 0, 1, 3));
    mad.src[2].file = File::kOutput;
    unsigned first = code.at;
    auto lo = [&](unsigned i) { return abi::le32_to_cpu(actual[(first+i)*2]); };
    auto hi = [&](unsigned i) { return abi::le32_to_cpu(actual[(first+i)*2+1]); };
    code.instruction(mad);
    assert(!code.error && code.at == first + 6);
    for (unsigned j = 0; j < 3; ++j) {
        assert((lo(j) >> 31) == (j == 2) && (lo(j+3) >> 31) == (j == 2));
        assert(((hi(j) >> 7) & 0x7ff) == 2 && !(hi(j) >> 31));
        assert(((hi(j+3) >> 7) & 0x7ff) == 0 && (hi(j+3) >> 31));
        assert(((hi(j) >> 21) & 127) == code.work+1 && (lo(j+3) & 511) == code.work+1);
        assert(((lo(j+3) >> 23) & 3) == (j+2)%3);
    }
    // DP3 performs a packed multiply, two ordered adds and a scalar move.
    Inst dp{};
    dp.op = Op::kDp3;
    dp.dst = odst(1, 1);
    dp.src[0] = dp.src[1] = isrc(0);
    first = code.at;
    code.instruction(dp);
    assert(!code.error && code.at == first + 6);
    assert(!(lo(0) >> 31) && !(lo(1) >> 31) && (lo(2) >> 31));
    for (unsigned j = 3; j < 5; ++j)
        assert((lo(j) >> 31) && ((lo(j) >> 23) & 3) == j-2 && ((hi(j) >> 7) & 0x7ff) == 0);
    // Predicated vector results must preserve the previous inactive lanes.
    first = code.at;
    code.depth = 1;
    code.instruction(mad);
    assert(!code.error && code.at == first + 9);
    for (unsigned j = 0; j < 3; ++j) {
        assert(((hi(j+3) >> 21) & 127) == code.work);
        assert((lo(j+6) & 511) == code.work+3 && ((lo(j+6) >> 13) & 511) == code.output);
    }
    // Two independent reads can share a clause even when the temporary
    // is reused. The dependent read must wait for the second result.
    Module tex;
    tex.stage = Stage::kFragment;
    tex.input(Sem::kGeneric);
    tex.temp(1);
    tex.emit(Op::kTex, rdst(0), isrc(0));
    tex.emit(Op::kMul, rdst(0), rsrc(0), rsrc(0));
    tex.emit(Op::kTex, rdst(0), isrc(0)).unit = 1;
    tex.emit(Op::kTex, rdst(0), rsrc(0)).unit = 2;
    vliw::StageCode reads{actual, tex, st.cb[1], nullptr, 0, 0};
    assert(!reads.compile());
    assert(reads.cf == 5 && reads.gprs == reads.work+5);
    assert(abi::le32_to_cpu(actual[3]) == (vliw::barrier | (1u << 22) | (1u << 10)));
    const unsigned fetch = abi::le32_to_cpu(actual[2])*2;
    assert((abi::le32_to_cpu(actual[fetch+1]) & 127) == reads.work+3);
    assert((abi::le32_to_cpu(actual[fetch+5]) & 127) == reads.work+4);
    assert(abi::le32_to_cpu(actual[7]) == (vliw::barrier | (1u << 22)));
    auto draw = [&] { return programmable(cmd, actual, 0, 0, 3, st, &cache); };
    auto check = [&] {
        std::memset(actual, 0, sizeof(actual));
        std::memset(expected, 0, sizeof(expected));
        assert(!draw());
        assert(bool(cmd.point) == bool(st.rs.flags & abi::kPipeRsProgPointSize));
        assert(!programmable(cmd, expected, 0, 0, 3, st));
        assert(!std::memcmp(actual, expected, sizeof(actual)));
    };
    check();
    st.rs.flags |= abi::kPipeRsProgPointSize;
    values[0] = 0x40000000;
    values[1] = 0;
    cmd.d.pixels[4] = abi::cpu_to_le32(0xbf800000);
    cmd.d.pixels[8] = abi::cpu_to_le32(0x41000000);
    check();
    assert(cache.hits == 1 && cache.misses == 1);
    cmd.d.pixels[12] = abi::cpu_to_le32(2);
    check();
    cmd.d.pixels[12] = 0;
    check();
    assert(cache.hits == 2 && cache.misses == 2);
    st.cb[0][0].bytes = 4;
    assert(draw());
    st.cb[0][0].bytes = 16;
    st.cb[1][2].mem.vram = 0;
    assert(draw());
    st.cb[1][2].mem.vram = 16;
    cache.invalidate(&ps);
    check();
    cache.invalidate(&vs);
    check();
    assert(cache.misses == 4);
    for (unsigned n = 0; n <= 32; ++n) {
        cmd.d.pixels[12] = abi::cpu_to_le32(n);
        check();
        check();
    }
    cmd.d.pixels[12] = abi::cpu_to_le32(33);
    assert(draw());
}
