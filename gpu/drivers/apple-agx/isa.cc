// Apple AGX (G13) instruction encoder
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/isa.h"

namespace fb::apple_agx::isa {

namespace {

// Instruction bits, little-endian: byte k of the encoding holds bits 8k..8k+7
struct Word {
    uint64_t w[2] = {};
    void set(uint32_t start, uint32_t size, uint64_t v) {
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t b = start + i;
            const uint64_t bit = 1ull << (b & 63);
            if (v >> i & 1) w[b >> 6] |= bit;
            else w[b >> 6] &= ~bit;
        }
    }
    bool any_from(uint32_t bit) const {
        for (uint32_t b = bit; b < 128; ++b)
            if (w[b >> 6] >> (b & 63) & 1) return true;
        return false;
    }
    uint8_t byte(uint32_t k) const { return static_cast<uint8_t>(w[k >> 3] >> (8 * (k & 7))); }
};

uint32_t hint(const Src& s) { return s.discard ? 3u : s.cache ? 2u : 1u; }

// ALUSrc: 6-bit value at off, 2 more at ext, 4-bit type after the value (applegpu.py:935)
void alu_src(Word& w, const Src& s, uint32_t off, uint32_t ext) {
    uint32_t value = 0, t = 0;
    if (s.k == Src::K::kImm) {
        value = s.n & 0xffu;
    } else if (s.k == Src::K::kUreg) {
        const uint32_t h = s.half();
        t = 0x4u | (s.size != Size::k16 ? 2u : 0u) | ((h >> 8) & 1u);
        value = h & 0xffu;
    } else if (s.k == Src::K::kReg) {
        t = (s.size == Size::k16 ? 0u : s.size == Size::k32 ? 0x8u : 0xcu) | hint(s);
        value = s.half();
    }
    w.set(off, 6, value & 63u);
    w.set(ext, 2, value >> 6);
    w.set(off + 6, 4, t);
}

// FloatSrc: ALUSrc and abs (bit 0), neg (bit 1) at m (applegpu.py:1317)
void float_src(Word& w, const Src& s, uint32_t off, uint32_t ext, uint32_t m) {
    alu_src(w, s, off, ext);
    w.set(m, 2, (s.abs ? 1u : 0u) | (s.neg ? 2u : 0u));
}

// MulSrc / AddSrc: ALUSrc and sign extension at off + 10 (applegpu.py:1136)
void ext_src(Word& w, const Src& s, uint32_t off, uint32_t ext) {
    alu_src(w, s, off, ext);
    w.set(off + 10, 1, s.sx ? 1u : 0u);
}

// CmpselSrc: 3-bit type, width of the destination (applegpu.py:1200)
void cmpsel_src(Word& w, const Src& s, uint32_t off, uint32_t ext) {
    uint32_t value = 0, t = 0;
    if (s.k == Src::K::kImm) {
        value = s.n & 0xffu, t = 4u;
    } else if (s.k == Src::K::kUreg) {
        const uint32_t h = s.half();
        t = 6u | ((h >> 8) & 1u), value = h & 0xffu;
    } else if (s.k == Src::K::kReg) {
        t = hint(s), value = s.half();
    }
    w.set(off, 6, value & 63u);
    w.set(ext, 2, value >> 6);
    w.set(off + 6, 3, t);
}

// ALUDst: value at 9, 2 more at ext, flags at 7: bit 0 cache, bit 1 32/64-bit (applegpu.py:788)
void alu_dst(Word& w, const Dst& d, uint32_t ext) {
    const uint32_t value = d.size == Size::k16 ? d.n : d.size == Size::k32 ? d.n * 2u : d.n * 2u + 1u;
    w.set(9, 6, value & 63u);
    w.set(ext, 2, value >> 6);
    w.set(7, 2, (d.cache ? 1u : 0u) | (d.size != Size::k16 ? 2u : 0u));
}

} // namespace

bool float_imm8(float f, uint8_t& out) {
    for (uint32_t v = 0; v < 256; ++v) {
        const uint32_t e = (v >> 4) & 7u, fr = v & 15u;
        float x = e == 0 ? static_cast<float>(fr) / 64.0f : static_cast<float>(16u + fr) * static_cast<float>(1u << e) / 128.0f;
        if (v & 0x80u) x = -x;
        if (__builtin_bit_cast(uint32_t, x) == __builtin_bit_cast(uint32_t, f)) {
            out = static_cast<uint8_t>(v);
            return true;
        }
    }
    return false;
}

uint32_t mem_fmt_item(MemFmt f) {
    switch (f) {
    case MemFmt::kI16: case MemFmt::kF16: case MemFmt::kU16Norm: case MemFmt::kS16Norm: return 2;
    case MemFmt::kI32: return 4;
    default: return 1;
    }
}

namespace {

void put(gpu::Vec<uint8_t>& out, const Word& w, uint32_t bytes) {
    for (uint32_t k = 0; k < bytes; ++k) (void)out.push(w.byte(k));
}

// Short form drops the last bytes when they are zero, L set selects the long form
void put_var(gpu::Vec<uint8_t>& out, Word& w, uint32_t short_bytes, uint32_t long_bytes, uint32_t lbit = 15) {
    const bool lng = w.any_from(short_bytes * 8);
    w.set(lbit, 1, lng ? 1u : 0u);
    put(out, w, lng ? long_bytes : short_bytes);
}

} // namespace

// applegpu.py:2311 (16-bit), 2341 (32-bit)
void Emitter::mov_imm(Dst d, uint32_t v) {
    Word w;
    w.set(0, 7, 0x62);
    if (d.size == Size::k16) {
        alu_dst(w, d, 44);
        w.set(16, 16, v);
        put_var(_out, w, 4, 6);
    } else {
        alu_dst(w, d, 60);
        w.set(16, 32, v);
        put_var(_out, w, 6, 8);
    }
}

// applegpu.py:2373
void Emitter::get_sr(Dst d, Sr sr) {
    Word w;
    w.set(0, 7, 0x72);
    alu_dst(w, d, 28);
    w.set(16, 6, static_cast<uint32_t>(sr) & 63u);
    w.set(26, 2, static_cast<uint32_t>(sr) >> 6);
    put(_out, w, 4);
}

// applegpu.py:3275, 3297, 3345
void Emitter::fadd(Dst d, Src a, Src b, bool sat) {
    Word w;
    w.set(0, 6, 0x2a);
    w.set(6, 1, sat);
    alu_dst(w, d, 44);
    float_src(w, a, 16, 42, 26);
    float_src(w, b, 28, 40, 38);
    put_var(_out, w, 4, 6);
}

void Emitter::fmul(Dst d, Src a, Src b, bool sat) {
    Word w;
    w.set(0, 6, 0x1a);
    w.set(6, 1, sat);
    alu_dst(w, d, 44);
    float_src(w, a, 16, 42, 26);
    float_src(w, b, 28, 40, 38);
    put_var(_out, w, 4, 6);
}

// applegpu.py:3210
void Emitter::fmadd(Dst d, Src a, Src b, Src c, bool sat) {
    Word w;
    w.set(0, 6, 0x3a);
    w.set(6, 1, sat);
    alu_dst(w, d, 60);
    float_src(w, a, 16, 58, 26);
    float_src(w, b, 28, 56, 38);
    float_src(w, c, 40, 54, 50);
    put_var(_out, w, 6, 8);
}

// applegpu.py:3392
void Emitter::funop(FUnop op, Dst d, Src a, bool sat) {
    Word w;
    w.set(0, 6, 0x0a);
    w.set(6, 1, sat);
    alu_dst(w, d, 44);
    float_src(w, a, 16, 42, 26);
    w.set(28, 6, static_cast<uint32_t>(op));
    put_var(_out, w, 4, 6);
}

// applegpu.py:2496
void Emitter::iadd(Dst d, Src a, Src b, bool sub, uint32_t shift, bool sat) {
    Word w;
    w.set(0, 6, 0x0e);
    w.set(6, 1, sat);
    w.set(27, 1, sub);
    alu_dst(w, d, 44);
    ext_src(w, a, 16, 42);
    ext_src(w, b, 28, 40);
    w.set(39, 1, shift & 1u);
    w.set(52, 2, shift >> 1);
    put(_out, w, 8);
}

// applegpu.py:2575
void Emitter::imadd(Dst d, Src a, Src b, Src c, bool sub, uint32_t shift, bool sat) {
    Word w;
    w.set(0, 6, 0x1e);
    w.set(6, 1, sat);
    w.set(27, 1, sub);
    alu_dst(w, d, 60);
    ext_src(w, a, 16, 58);
    ext_src(w, b, 28, 56);
    ext_src(w, c, 40, 54);
    w.set(39, 1, shift & 1u);
    w.set(52, 2, shift >> 1);
    put(_out, w, 8);
}

// applegpu.py:2947: tt0..tt3 at bits 26, 27, 38, 39
void Emitter::bitop(uint8_t tt, Dst d, Src a, Src b) {
    Word w;
    w.set(0, 7, 0x7e);
    w.set(26, 2, tt & 3u);
    w.set(38, 2, (tt >> 2) & 3u);
    alu_dst(w, d, 44);
    alu_src(w, a, 16, 42);
    alu_src(w, b, 28, 40);
    put(_out, w, 6);
}

namespace {

// applegpu.py:2698-2800: bit 15 and bits 26-27 select the operation
void bitfield(gpu::Vec<uint8_t>& out, uint32_t b15, uint32_t op, Dst d, Src a, Src b, const Src* c, uint32_t m) {
    Word w;
    w.set(0, 7, 0x2e);
    w.set(15, 1, b15);
    w.set(26, 2, op);
    alu_dst(w, d, 60);
    alu_src(w, a, 16, 58);
    alu_src(w, b, 28, 56);
    if (c) {
        alu_src(w, *c, 40, 54);
        w.set(38, 2, m & 3u);
        w.set(50, 2, (m >> 2) & 3u);
        w.set(63, 1, m >> 4);
    }
    put(out, w, 8);
}

} // namespace

void Emitter::bfi(Dst d, Src a, Src b, Src c, uint32_t m) { bitfield(_out, 0, 0, d, a, b, &c, m); }
void Emitter::bfeil(Dst d, Src a, Src b, Src c, uint32_t m) { bitfield(_out, 1, 0, d, a, b, &c, m); }
void Emitter::asr(Dst d, Src a, Src b) { bitfield(_out, 1, 1, d, a, b, nullptr, 0); }

// applegpu.py:2657
void Emitter::convert(Conv mode, Dst d, Src s, Round r) {
    Word w;
    w.set(0, 7, 0x3e);
    w.set(15, 1, 1);
    w.set(16, 6, static_cast<uint32_t>(mode));
    w.set(26, 2, static_cast<uint32_t>(r));
    alu_dst(w, d, 44);
    alu_src(w, s, 28, 40);
    put(_out, w, 6);
}

// applegpu.py:3885, 3923: no inversion bit, an inverted condition swaps the results
void Emitter::icmpsel(ICond cc, Dst d, Src a, Src b, Src x, Src y) {
    Word w;
    w.set(0, 7, 0x12);
    w.set(61, 3, static_cast<uint32_t>(cc) & 7u);
    alu_dst(w, d, 76);
    alu_src(w, a, 16, 74);
    alu_src(w, b, 28, 72);
    const bool swap = static_cast<uint32_t>(cc) & 8u;
    cmpsel_src(w, swap ? y : x, 40, 70);
    cmpsel_src(w, swap ? x : y, 52, 68);
    put_var(_out, w, 8, 10);
}

void Emitter::fcmpsel(FCond cc, Dst d, Src a, Src b, Src x, Src y) {
    Word w;
    w.set(0, 7, 0x02);
    w.set(61, 3, static_cast<uint32_t>(cc) & 7u);
    alu_dst(w, d, 76);
    float_src(w, a, 16, 74, 26);
    float_src(w, b, 28, 72, 38);
    const bool swap = static_cast<uint32_t>(cc) & 8u;
    cmpsel_src(w, swap ? y : x, 40, 70);
    cmpsel_src(w, swap ? x : y, 52, 68);
    put_var(_out, w, 8, 10);
}

namespace {

// applegpu.py:3670-3884: op 0 if, 1 else, 2 while; cc at 13, inversion at 8, push count at 11
void cmp_mask(gpu::Vec<uint8_t>& out, bool fl, uint32_t op, uint32_t cc, Src a, Src b, uint32_t n) {
    Word w;
    w.set(0, 7, fl ? 0x42 : 0x52);
    w.set(9, 2, op);
    w.set(11, 2, n);
    w.set(13, 3, cc & 7u);
    w.set(8, 1, cc >> 3);
    if (fl) {
        float_src(w, a, 16, 42, 26);
        float_src(w, b, 28, 40, 38);
    } else {
        alu_src(w, a, 16, 42);
        alu_src(w, b, 28, 40);
    }
    put(out, w, 6);
}

} // namespace

void Emitter::if_icmp(ICond cc, Src a, Src b, uint32_t n) { cmp_mask(_out, false, 0, static_cast<uint32_t>(cc), a, b, n); }
void Emitter::else_icmp(ICond cc, Src a, Src b, uint32_t n) { cmp_mask(_out, false, 1, static_cast<uint32_t>(cc), a, b, n); }
void Emitter::while_icmp(ICond cc, Src a, Src b, uint32_t n) { cmp_mask(_out, false, 2, static_cast<uint32_t>(cc), a, b, n); }
void Emitter::if_fcmp(FCond cc, Src a, Src b, uint32_t n) { cmp_mask(_out, true, 0, static_cast<uint32_t>(cc), a, b, n); }

// applegpu.py:3638
void Emitter::pop_exec(uint32_t n) {
    Word w;
    w.set(0, 7, 0x52);
    w.set(9, 2, 3);
    w.set(11, 2, n);
    put(_out, w, 6);
}

// applegpu.py:3599, 3611: signed byte offset from the jump at bit 16
size_t Emitter::jmp_exec_any() {
    const size_t at = pos();
    Word w;
    w.set(0, 16, 0xc000);
    put(_out, w, 6);
    return at;
}

size_t Emitter::jmp_exec_none() {
    const size_t at = pos();
    Word w;
    w.set(0, 16, 0xc020);
    put(_out, w, 6);
    return at;
}

void Emitter::patch_branch(size_t at, size_t target) {
    const uint32_t off = static_cast<uint32_t>(static_cast<int32_t>(target) - static_cast<int32_t>(at));
    for (uint32_t k = 0; k < 4; ++k) _out[at + 2 + k] = static_cast<uint8_t>(off >> (8 * k));
}

// applegpu.py:3555, 3565
void Emitter::stop() {
    Word w;
    w.set(0, 16, 0x88);
    put(_out, w, 2);
}

void Emitter::trap() {
    Word w;
    w.set(0, 16, 0x08);
    put(_out, w, 2);
}

// applegpu.py:4475
void Emitter::wait(uint32_t slot) {
    Word w;
    w.set(0, 8, 0x38);
    w.set(8, 1, slot);
    put(_out, w, 2);
}

namespace {

// applegpu.py:4896-5200; constants u1 (26), u3 (28), u4 (44), u5 (50) as listed for device_load / device_store
void device_mem(gpu::Vec<uint8_t>& out, bool store, MemFmt fmt, uint32_t mask, Src r, Src base, Src offset,
                bool offset_unsigned, uint32_t shift, uint32_t slot) {
    Word w;
    const uint32_t f = static_cast<uint32_t>(fmt);
    w.set(0, 7, store ? 0x45 : 0x05);
    w.set(7, 3, f & 7u);
    w.set(48, 1, f >> 3);
    w.set(52, 4, mask);
    const uint32_t rv = r.half();
    w.set(10, 6, rv & 63u);
    w.set(40, 2, rv >> 6);
    w.set(49, 1, r.size != Size::k16);
    const uint32_t bv = base.half();
    w.set(16, 4, bv & 15u);
    w.set(36, 4, bv >> 4);
    w.set(27, 1, base.k == Src::K::kUreg);
    const uint32_t ov = offset.k == Src::K::kImm ? offset.n : offset.half();
    w.set(20, 4, ov & 15u);
    w.set(32, 4, (ov >> 4) & 15u);
    w.set(56, 8, ov >> 8);
    w.set(24, 1, offset.k == Src::K::kImm);
    w.set(25, 1, offset_unsigned);
    w.set(42, 2, shift);
    w.set(30, 1, slot);
    w.set(26, 1, 1);
    if (store) w.set(45, 2, 2);
    else w.set(44, 3, 4);
    put_var(out, w, 6, 8, 47);
}

} // namespace

void Emitter::device_load(MemFmt fmt, uint32_t mask, Src r, Src base, Src offset, bool offset_unsigned, uint32_t shift,
                          uint32_t slot) {
    device_mem(_out, false, fmt, mask, r, base, offset, offset_unsigned, shift, slot);
}

void Emitter::device_store(MemFmt fmt, uint32_t mask, Src r, Src base, Src offset, bool offset_unsigned, uint32_t shift,
                           uint32_t slot) {
    device_mem(_out, true, fmt, mask, r, base, offset, offset_unsigned, shift, slot);
}

// Constants as Mesa on single-cluster G13 (agx_opcodes.py:311-314); bit 45 is the multi-cluster coherency bit
void Emitter::atomic(AtomicOp op, Src r, Src base, Src index, bool index_unsigned, Src s, uint32_t slot) {
    Word w;
    w.set(0, 6, 0x15);
    w.set(6, 4, static_cast<uint32_t>(op));
    const bool ret = r.k != Src::K::kNone;
    const uint32_t rv = ret ? r.half() : 0;
    w.set(10, 6, rv & 63u);
    w.set(40, 2, rv >> 6);
    w.set(47, 1, ret);
    const uint32_t bv = base.half();
    w.set(16, 4, bv & 15u);
    w.set(36, 4, bv >> 4);
    w.set(27, 1, base.k == Src::K::kUreg);
    const uint32_t ov = index.k == Src::K::kImm ? index.n : index.half();
    w.set(20, 4, ov & 15u);
    w.set(32, 4, (ov >> 4) & 15u);
    w.set(56, 8, ov >> 8);
    w.set(24, 1, index.k == Src::K::kImm);
    w.set(25, 1, index_unsigned);
    w.set(26, 1, 1);
    w.set(30, 1, slot);
    w.set(31, 1, 1);
    w.set(44, 1, 1);
    w.set(46, 1, 1);
    w.set(48, 8, s.half());
    put(_out, w, 8);
}

void Emitter::memory_barrier(uint32_t a, uint32_t b, uint32_t c) {
    Word w;
    w.set(0, 8, 0xf5);
    w.set(8, 2, b);
    w.set(10, 2, a);
    w.set(12, 4, c);
    put(_out, w, 2);
}

namespace {
// Local memory base: 16-bit register, uniform (At 1 | bit 8 << 1) or immediate 0 (At 2), agx_pack.c:225-242
void local_base(Word& w, Src base) {
    const uint32_t v = base.k == Src::K::kImm ? 0u : base.half();
    w.set(16, 6, v & 63u);
    w.set(58, 2, (v >> 6) & 3u);
    w.set(22, 2, base.k == Src::K::kImm ? 2u : base.k == Src::K::kUreg ? 1u | (v >> 8) << 1 : 0u);
}
void local_index(Word& w, Src index) {
    const uint32_t v = index.k == Src::K::kImm ? index.n : index.half();
    w.set(28, 6, v & 63u);
    w.set(48, 10, v >> 6);
    w.set(34, 1, index.k == Src::K::kImm);
}
} // namespace

void Emitter::local_load(uint32_t mask, Src r, Src base, Src index) {
    Word w;
    w.set(0, 7, 0x69);
    w.set(8, 1, 1);
    w.set(9, 6, r.half() & 63u);
    w.set(60, 2, r.half() >> 6);
    w.set(15, 1, 1);
    local_base(w, base);
    w.set(24, 4, static_cast<uint32_t>(MemFmt::kI32));
    local_index(w, index);
    w.set(36, 4, mask);
    put(_out, w, 8);
}

void Emitter::local_store(uint32_t mask, Src r, Src base, Src index) {
    Word w;
    w.set(0, 7, 0x29);
    w.set(8, 1, 1);
    w.set(9, 6, r.half() & 63u);
    w.set(60, 2, r.half() >> 6);
    w.set(15, 1, 1);
    local_base(w, base);
    w.set(24, 4, static_cast<uint32_t>(MemFmt::kI32));
    local_index(w, index);
    w.set(36, 4, mask);
    put(_out, w, 8);
}

void Emitter::local_atomic(AtomicOp op, Src r, Src base, Src index, Src s) {
    Word w;
    w.set(0, 6, 0x19);
    const bool ret = r.k != Src::K::kNone;
    const uint32_t rv = ret ? r.half() : 0;
    w.set(8, 1, ret);
    w.set(9, 6, rv & 63u);
    w.set(60, 2, rv >> 6);
    w.set(15, 1, 1);
    local_base(w, base);
    w.set(24, 4, static_cast<uint32_t>(op));
    local_index(w, index);
    w.set(36, 1, 1);
    w.set(38, 1, ret);
    w.set(47, 1, 1);
    w.set(64, 8, s.half());
    put(_out, w, 10);
}

void Emitter::threadgroup_barrier() {
    Word w;
    w.set(0, 8, 0x68);
    put(_out, w, 2);
}

namespace {

// Long form always, as Mesa: i1 1 at 26, i2 0 at 36, i5 4 at 44
void stack_mem(gpu::Vec<uint8_t>& out, bool store, MemFmt fmt, uint32_t mask, uint32_t rv, bool r32, uint32_t off,
               uint32_t slot) {
    Word w;
    const uint32_t f = static_cast<uint32_t>(fmt);
    w.set(0, 8, store ? 0xb5 : 0x35);
    w.set(8, 2, f & 3u);
    w.set(50, 2, f >> 2);
    w.set(10, 6, rv & 63u);
    w.set(40, 2, rv >> 6);
    w.set(49, 1, r32);
    w.set(20, 4, off & 15u);
    w.set(32, 4, (off >> 4) & 15u);
    w.set(56, 8, (off >> 8) & 0xffu);
    w.set(24, 1, 1);
    w.set(26, 1, 1);
    w.set(30, 1, slot);
    w.set(44, 3, 4);
    w.set(47, 1, 1);
    w.set(52, 4, mask);
    put(out, w, 8);
}

} // namespace

void Emitter::stack_store(MemFmt fmt, uint32_t mask, Src r, uint32_t off) {
    stack_mem(_out, true, fmt, mask, r.half(), r.size != Size::k16, off, 0);
}

void Emitter::stack_load(MemFmt fmt, uint32_t mask, Dst r, uint32_t off, uint32_t slot) {
    stack_mem(_out, false, fmt, mask, r.size == Size::k16 ? r.n : r.n * 2u, r.size != Size::k16, off, slot);
}

// agx_pack.c:1156-1171: i1 1 at 26, i2 2 at 36, constants 1 at 16 and 24
void Emitter::stack_adjust(int32_t dwords) {
    const uint32_t v = static_cast<uint32_t>(dwords) & 0xffffu;
    Word w;
    w.set(0, 8, 0xb5);
    w.set(16, 4, 1);
    w.set(24, 2, 1);
    w.set(26, 1, 1);
    w.set(36, 3, 2);
    w.set(47, 1, 1);
    w.set(20, 4, v & 15u);
    w.set(32, 4, (v >> 4) & 15u);
    w.set(56, 8, v >> 8);
    put(_out, w, 8);
}

void Emitter::doorbell(uint32_t imm) {
    Word w;
    w.set(0, 16, 0x20);
    w.set(16, 8, 6);
    w.set(32, 8, 0x28);
    w.set(40, 8, imm);
    put(_out, w, 6);
}

namespace {
// Fields as agx_pack.c:1106-1113 packs them, its constants (q4, q5 16, bits 24, 26, 47) UNVERIFIED
void stack_map_word(gpu::Vec<uint8_t>& out, bool map, uint32_t half, uint32_t slot) {
    Word w;
    w.set(0, 8, 0x75);
    w.set(16, 1, map);
    w.set(10, 6, half & 63u);
    w.set(40, 2, half >> 6);
    w.set(20, 4, slot & 15u);
    w.set(32, 4, (slot >> 4) & 15u);
    w.set(56, 8, slot >> 8);
    w.set(24, 1, 1);
    w.set(26, 1, 1);
    w.set(42, 5, 16);
    w.set(47, 1, 1);
    w.set(48, 5, 16);
    put(out, w, 8);
}
} // namespace

void Emitter::stack_map(uint32_t slot, Src r) { stack_map_word(_out, true, r.half(), slot); }
void Emitter::stack_unmap(Dst d, uint32_t slot) { stack_map_word(_out, false, d.n * 2u, slot); }

// applegpu.py:4686: D at 9 (type at 8, extension at 56, count at 30), I at 16, J at 24
void Emitter::iter(Dst d, uint32_t count, uint32_t cf, bool persp, uint32_t w_cf) {
    Word w;
    w.set(0, 6, 0x21);
    w.set(6, 1, persp);
    const uint32_t dv = d.size == Size::k16 ? d.n : d.n * 2u;
    w.set(9, 6, dv & 63u);
    w.set(56, 2, dv >> 6);
    w.set(8, 1, d.size != Size::k16);
    w.set(30, 2, count & 3u);
    w.set(16, 6, cf & 63u);
    w.set(58, 2, cf >> 6);
    if (persp) {
        w.set(24, 6, w_cf & 63u);
        w.set(60, 2, w_cf >> 6);
    }
    put_var(_out, w, 4, 8);
}

// applegpu.py:4748
void Emitter::ldcf(Dst d, uint32_t count, uint32_t cf) {
    Word w;
    w.set(0, 6, 0x21);
    w.set(6, 2, 2);
    const uint32_t dv = d.size == Size::k16 ? d.n : d.n * 2u;
    w.set(9, 6, dv & 63u);
    w.set(56, 2, dv >> 6);
    w.set(8, 1, d.size != Size::k16);
    w.set(30, 2, count & 3u);
    w.set(16, 6, cf & 63u);
    w.set(58, 2, cf >> 6);
    put_var(_out, w, 4, 8);
}

// applegpu.py:4863: register at 10 (32-bit numbers), immediate index at 16 (type bit 23). Bit 31 is set as the
// blob does (agx_pack.c ST_VARY), UNVERIFIED.
void Emitter::st_var(uint32_t reg, uint32_t index, bool final) {
    Word w;
    w.set(0, 10, final ? 0x91 : 0x11);
    w.set(10, 5, reg & 31u);
    w.set(24, 2, reg >> 5);
    w.set(16, 6, index & 63u);
    w.set(26, 2, index >> 6);
    w.set(23, 1, 1);
    w.set(31, 1, 1);
    put(_out, w, 4);
}

// applegpu.py:5538-5620. q3 = 12 is what the blob sets (agx_pack.c TEXTURE_SAMPLE), UNVERIFIED.
void Emitter::texture(const Tex& t) {
    Word w;
    w.set(0, 8, t.load ? 0x71 : 0x31);
    const uint32_t rv = t.d.size == Size::k16 ? t.d.n : t.d.n * 2u;
    w.set(9, 6, rv & 63u);
    w.set(72, 2, rv >> 6);
    w.set(8, 1, t.d.size != Size::k16);
    w.set(48, 4, t.mask);
    w.set(32, 6, t.texture & 63u);
    w.set(78, 2, t.texture >> 6);
    w.set(56, 6, t.sampler & 63u);
    w.set(92, 2, t.sampler >> 6);
    const uint32_t dim = static_cast<uint32_t>(t.dim);
    w.set(40, 3, dim & 7u);
    w.set(71, 1, dim >> 3);
    const uint32_t cv = t.coords.half();
    w.set(16, 6, cv & 63u);
    w.set(74, 2, cv >> 6);
    w.set(52, 4, static_cast<uint32_t>(t.lod));
    if (t.lod != LodMode::kAuto) {
        const uint32_t lv = t.lod_reg.half();
        w.set(24, 6, lv & 63u);
        w.set(76, 2, lv >> 6);
    }
    if (t.compare || t.offset) {
        w.set(23, 1, t.compare);
        const uint32_t ov = t.compare ? t.compare_reg.half() : t.offset_reg.half();
        w.set(80, 6, ov & 63u);
        w.set(94, 2, ov >> 6);
        w.set(91, 1, t.offset);
    }
    w.set(87, 3, t.gather); // agx_pack.c extend bit 23
    w.set(30, 2, t.query_lod ? 2u : 0u);
    w.set(43, 4, t.coherent ? 13u : 12u);
    w.set(63, 1, t.slot);
    put_var(_out, w, 8, 12);
}

namespace {

// applegpu.py:4517: O byte offset at 28 (2 more at 40), sample mask S at 42 / 56 (type at 22: 0 immediate, 1 16-bit
// register), R at 9 / 60. Bit 55 is set as the blob does (agx_pack.c ST_TILE 0x0380FC << 40), UNVERIFIED.
void tile(gpu::Vec<uint8_t>& out, bool load, MemFmt fmt, uint32_t mask, uint32_t half, bool r32, uint32_t off, Src s) {
    Word w;
    w.set(0, 6, 0x09);
    w.set(6, 1, load);
    w.set(9, 6, half & 63u);
    w.set(60, 2, half >> 6);
    w.set(8, 1, r32);
    w.set(24, 4, static_cast<uint32_t>(fmt));
    w.set(35, 1, load);
    w.set(36, 4, mask);
    w.set(28, 7, off & 127u);
    w.set(40, 2, off >> 7);
    const uint32_t sv = s.k == Src::K::kReg ? s.half() : s.n & 0xffu;
    w.set(42, 6, sv & 63u);
    w.set(56, 2, sv >> 6);
    w.set(22, 2, s.k == Src::K::kReg ? 1u : 0u);
    w.set(55, 1, 1);
    put_var(out, w, 8, 10);
}

} // namespace

void Emitter::st_tile(MemFmt fmt, uint32_t mask, Src r, uint32_t off, Src samples) {
    tile(_out, false, fmt, mask, r.half(), r.size != Size::k16, off, samples);
}

void Emitter::ld_tile(MemFmt fmt, uint32_t mask, Dst d, uint32_t off, Src samples) {
    tile(_out, true, fmt, mask, d.size == Size::k16 ? d.n : d.n * 2u, d.size != Size::k16, off, samples);
}

// Constants as agx_opcodes.py:395 (bit 23) and agx_pack.c:946-987 (coherency 9 at bit 43); dim bit 3 at 55 as applegpu
void Emitter::image_write(Src r, Src coords, uint32_t lod, uint32_t pbe, TexDim dim) {
    Word w;
    w.set(0, 8, 0xf1);
    w.set(8, 1, 1);
    const uint32_t rv = r.half(), cv = coords.half(), d = static_cast<uint32_t>(dim);
    w.set(9, 6, rv & 63u);
    w.set(56, 2, rv >> 6);
    w.set(16, 6, cv & 63u);
    w.set(58, 2, cv >> 6);
    w.set(23, 1, 1);
    w.set(24, 6, lod & 63u);
    w.set(60, 2, lod >> 6);
    w.set(31, 1, 1);
    w.set(32, 6, pbe & 63u);
    w.set(62, 2, pbe >> 6);
    w.set(40, 3, d & 7u);
    w.set(55, 1, d >> 3);
    w.set(43, 4, 9);
    const bool l = (w.w[0] >> 48) != 0;
    w.set(15, 1, l);
    put(_out, w, l ? 8 : 6);
}

// Long form always (agx_pack.c:1017-1034): bit 31 marks an immediate LOD 0, bit 67 Mesa's unk3, 9 at bit 43 as there
void Emitter::block_image_store(MemFmt fmt, uint32_t pbe, uint32_t off_reg, TexDim dim, uint32_t coord_half) {
    const uint32_t f = static_cast<uint32_t>(fmt), d = static_cast<uint32_t>(dim), r = off_reg * 2u, c = coord_half;
    Word w;
    w.set(0, 8, 0xb1);
    w.set(8, 1, f & 1u);
    w.set(9, 6, r & 63u);
    w.set(15, 1, 1);
    w.set(16, 6, c & 63u);
    w.set(58, 2, c >> 6);
    w.set(31, 1, 1);
    w.set(32, 6, pbe & 63u);
    w.set(40, 3, d & 7u);
    w.set(43, 4, 9);
    w.set(55, 1, d >> 3 & 1u);
    w.set(56, 2, r >> 6);
    w.set(64, 3, f >> 1);
    w.set(67, 1, 1);
    put(_out, w, 10);
}

// applegpu.py:6021 (SampleMaskDesc flags_type 1 at 8 and DiscardMaskDesc at 23: 1 immediate, 0 16-bit register)
void Emitter::sample_mask(Src targets, Src live) {
    auto val = [](const Src& s) { return s.k == Src::K::kReg ? static_cast<uint32_t>(s.half()) : s.n & 0xffu; };
    const uint32_t t = val(targets), l = val(live);
    Word w;
    w.set(0, 8, 0xc1);
    w.set(8, 1, targets.k != Src::K::kReg);
    w.set(9, 6, t & 63u);
    w.set(24, 2, t >> 6);
    w.set(23, 1, live.k != Src::K::kReg);
    w.set(16, 6, l & 63u);
    w.set(26, 2, l >> 6);
    put(_out, w, 4);
}

// applegpu.py:6030: depth as two consecutive halves, z bit 29
void Emitter::zs_emit_depth(uint32_t reg) {
    Word w;
    w.set(0, 8, 0x41);
    w.set(8, 1, 1);
    w.set(9, 6, 63);
    w.set(24, 2, 3);
    const uint32_t h = reg * 2u;
    w.set(16, 6, h & 63u);
    w.set(26, 2, h >> 6);
    w.set(29, 1, 1);
    put(_out, w, 4);
}

// applegpu.py:4466 (wait_pix 0x48); the values come from the blob (agx_compile.c writeout), UNVERIFIED
void Emitter::wait_pix(uint32_t i, uint32_t j) {
    Word w;
    w.set(0, 8, 0x48);
    w.set(8, 10, i);
    w.set(22, 2, j);
    put(_out, w, 4);
}

} // namespace fb::apple_agx::isa
