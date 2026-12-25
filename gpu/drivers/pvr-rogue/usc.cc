// PowerVR Rogue BXE-4-32 USC instruction encoder and small fragment shader emitter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/usc.h"
#include "abi/drm.h"

namespace pvr::rogue::usc {

namespace {

struct Range {
    uint16_t start;
    uint8_t num;
};

// Distributes source bits across destination ranges ordered MSB..LSB (Mesa
// rogue_distribute_value()).
void distribute(uint64_t source, const Range* ranges, uint32_t nranges, uint32_t dest_size,
                uint8_t* dest) {
    int32_t total_bits_left = 0;
    for (uint32_t i = 0; i < nranges; ++i) total_bits_left += ranges[i].num;
    for (uint32_t i = 0; i < nranges; ++i) {
        int32_t dest_bit = ranges[i].start;
        int32_t bits_left = ranges[i].num;
        const uint32_t start = ranges[i].start, num = ranges[i].num;
        const uint32_t bytes_covered = ((num - 1u) / 8u) + ((num % 8u) > ((start % 8u) + 1u) ? 1u : 0u);
        const int32_t base_byte = static_cast<int32_t>(dest_size) - static_cast<int32_t>(start / 8u) - 1;
        for (uint32_t b = 0; b <= bytes_covered; ++b) {
            const int32_t max_bits = (dest_bit % 8) + 1;
            const int32_t bits_to_place = bits_left < max_bits ? bits_left : max_bits;
            const int32_t dest_byte_bit = dest_bit % 8;
            const int32_t source_bit = total_bits_left - 1;
            if (bits_to_place <= 0) break;
            const uint64_t mask = ((uint64_t{1} << bits_to_place) - 1u)
                                  << (source_bit - bits_to_place + 1);
            uint64_t value_masked = (source & mask) >> (1 + source_bit - bits_to_place);
            value_masked <<= (1 + dest_byte_bit - bits_to_place);
            dest[base_byte + static_cast<int32_t>(b)] |= static_cast<uint8_t>(value_masked & 0xffu);
            dest_bit -= max_bits;
            bits_left -= bits_to_place;
            total_bits_left -= bits_to_place;
        }
    }
}

uint32_t reg311(Reg r) { return static_cast<uint32_t>(r.num) | (static_cast<uint32_t>(r.bank) << 11u); }
uint32_t reg38(Reg r) { return static_cast<uint32_t>(r.num) | (static_cast<uint32_t>(r.bank) << 8u); }
uint32_t reg28(Reg r) { return static_cast<uint32_t>(r.num) | (static_cast<uint32_t>(r.bank) << 8u); }
// Operand fits a fixed template field of bank_bits / num_bits
bool fits(Reg r, uint32_t bank_bits, uint32_t num_bits) { return r.bank < (1u << bank_bits) && r.num < (1u << num_bits); }

void copy_base(uint8_t* out, const uint8_t* base, uint32_t size) {
    for (uint32_t i = 0; i < size; ++i) out[i] = base[i];
}

void put311(uint8_t* out, uint32_t size, uint32_t value, const Range* ranges, uint32_t n) {
    distribute(value, ranges, n, size, out);
}
void put28(uint8_t* out, uint32_t size, Reg r, const Range* ranges, uint32_t n) {
    distribute(reg28(r), ranges, n, size, out);
}

// Common destination register mapping (r3_11, five ranges).
constexpr Range kDst311[] = {{35, 2}, {46, 1}, {38, 3}, {33, 2}, {45, 6}};
constexpr Range kMaxDst311[] = {{11, 2}, {22, 1}, {14, 3}, {9, 2}, {21, 6}};
// Common source register mapping (r3_11, six ranges).
constexpr Range kSrc311[] = {{43, 1}, {52, 1}, {70, 1}, {47, 3}, {41, 1}, {50, 1}, {69, 6}};
// Common second source mapping (r2_8, five ranges).
constexpr Range kSrc28[] = {{51, 1}, {61, 1}, {40, 1}, {49, 2}, {60, 5}};
// Alternative r3_11 operand layout used by PACK/MOV sources.
constexpr Range kSrc311b[] = {{75, 2}, {86, 1}, {66, 3}, {73, 2}, {85, 6}};
// FMA/MUL operand layouts.
constexpr Range kFmaDst[] = {{27, 2}, {38, 1}, {30, 3}, {25, 2}, {37, 6}};
constexpr Range kFmaS0[] = {{59, 1}, {76, 1}, {94, 1}, {57, 1}, {74, 1}, {93, 6}};
constexpr Range kFmaS1[] = {{75, 1}, {85, 1}, {56, 1}, {73, 2}, {84, 5}};
constexpr Range kFmaS2[] = {{63, 1}, {71, 2}, {62, 2}, {69, 6}};
constexpr Range kMulDst[] = {{43, 2}, {54, 1}, {46, 3}, {41, 2}, {53, 6}};
constexpr Range kMulS0[] = {{75, 1}, {84, 1}, {102, 1}, {79, 3}, {73, 1}, {82, 1}, {101, 6}};
constexpr Range kMulS1[] = {{83, 1}, {93, 1}, {72, 1}, {81, 2}, {92, 5}};
// MOV_IMM immediate lanes.
constexpr Range kImmRanges[] = {{71, 8}, {79, 8}, {87, 8}, {95, 8}};
constexpr Range kOlchk[] = {{115, 1}};
constexpr Range kFmaSat[] = {{104, 1}};
constexpr Range kMulSat[] = {{108, 1}};

} // namespace

uint32_t enc_end_frag(uint8_t* out) {
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0xee, 0x00, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 8);
    return 8;
}

uint32_t enc_end_vert(uint8_t* out) {
    static constexpr uint8_t kBase[8] = {0x44, 0xa0, 0x80, 0x05, 0x00, 0x00, 0x00, 0xff};
    copy_base(out, kBase, 8);
    return 8;
}

uint32_t enc_wdf(uint8_t* out, uint32_t drc, uint32_t pad) {
    // BXE WDF is a 4-byte control instruction group; a trailing pco align
    // pad (0xf0 | pad/2, then 0xff bytes) is folded into the group length.
    static constexpr uint8_t kBase[4] = {0x02, 0x80, 0x6a, 0xff};
    if (pad > 14u || (pad & 1u)) pad = 0u;
    copy_base(out, kBase, 4);
    // DRC is bit 47 in the 8-byte Mesa layout -> bit 7 of byte 2 here.
    if (drc & 1u) out[2] |= 0x80u;
    if (pad) {
        out[0] = static_cast<uint8_t>((4u + pad) / 2u);
        out[4] = static_cast<uint8_t>(0xf0u | (pad / 2u));
        for (uint32_t i = 1u; i < pad; ++i) out[4u + i] = 0xffu;
        return 4u + pad;
    }
    return 4;
}

uint32_t enc_smp2d(uint8_t* out, Reg dst, uint32_t drc, Reg coord, Reg image,
                   Reg sampler, uint32_t channels, bool fcnorm, bool nncoords) {
    (void)drc; // only DRC 0 is encoded in this first-milestone form
    // Lower sources use the 3-byte-bank / 8-bit-index three-source variant
    // (I_THREE_LO_3B8I_2B8I_3B8I_3M): s0=image, s1=coordinates, s2=sampler.
    // Upper sources use s3=const0 and s4=result; 1-bit bank/5-bit index when
    // the result fits (captured form), else the 2-bit bank/7-bit index form.
    if (drc || image.num > 255u || coord.num > 255u || sampler.num > 255u ||
        image.bank > 7u || coord.bank > 7u || sampler.bank > 7u)
        return 0u;
    const bool upper_short = dst.bank <= 1u && dst.num <= 31u;
    if (!upper_short && (dst.bank > 3u || dst.num > 127u)) return 0u;
    if (channels < 1u || channels > 4u) return 0u;

    uint8_t b[14]{};
    // Two-byte main instruction-group header: da=5 (2 header + 3 backend),
    // oporg=be (2), total length 14 bytes => 7 words. Both upper variants
    // total 14 bytes (with/without the odd-length 0xff word pad).
    b[0] = 0x57u;
    b[1] = 0x20u;

    // Backend instruction bytes (3 bytes of the EXTAB/EXTABC smp form).
    b[2] = static_cast<uint8_t>(0xe4u | (fcnorm ? 0x10u : 0u)); // dma/smp op, DRC 0
    b[3] = static_cast<uint8_t>(0x10u | (2u << 5u) | ((channels - 1u) << 2u)); // 2D, chan
    b[4] = static_cast<uint8_t>(nncoords ? 0x08u : 0u); // all other flags 0

    // Lower sources (5 bytes): ext0/ext1/ext2=1, ext4=0, sel=0, mux=0.
    const uint32_t sb0 = image.bank, n0 = image.num;
    const uint32_t sb1 = coord.bank, n1 = coord.num;
    const uint32_t sb2 = sampler.bank, n2 = sampler.num;
    b[5] = static_cast<uint8_t>(0x80u | ((sb0 & 1u) << 6u) | (n0 & 0x3fu));
    b[6] = static_cast<uint8_t>(0x40u | ((sb1 & 1u) << 5u) | (n1 & 0x1fu));
    b[7] = static_cast<uint8_t>(0x80u | (((sb0 >> 1u) & 1u) << 4u) |
                                (((sb1 >> 1u) & 1u) << 3u) |
                                (((n0 >> 6u) & 1u) << 2u) | ((n1 >> 5u) & 3u));
    b[8] = static_cast<uint8_t>(((sb2 & 3u) << 6u) | (n2 & 0x3fu));
    b[9] = static_cast<uint8_t>((((sb2 >> 2u) & 1u) << 7u) |
                                (((n2 >> 6u) & 3u) << 5u) |
                                (((sb0 >> 2u) & 1u) << 3u) |
                                (((n0 >> 7u) & 1u) << 1u) |
                                ((n1 >> 7u) & 1u));

    // Upper sources: s3 = const 0 (bank 0, num 0), s4 = destination.
    uint32_t at = 10u;
    if (upper_short) {
        b[at++] = 0x80u; // ext0=1, sb3=0, n3=0
        b[at++] = static_cast<uint8_t>(0x80u | ((dst.bank & 1u) << 5u) |
                                       (dst.num & 0x1fu));
        b[at++] = 0x00u; // iss: is1..is5 select ft0/ft1 defaults
        b[at++] = 0xffu; // odd-length word padding
    } else {
        b[at++] = 0x80u; // ext0=1, sb3=0, n3=0
        b[at++] = static_cast<uint8_t>(0xc0u | ((dst.bank & 1u) << 5u) |
                                       (dst.num & 0x1fu));
        b[at++] = static_cast<uint8_t>((((dst.bank >> 1u) & 1u) << 3u) |
                                       (((dst.num >> 5u) & 3u)));
        b[at++] = 0x00u; // iss
    }
    copy_base(out, b, at);
    return at;
}

uint32_t enc_ditr(uint8_t* out, Reg dst, uint32_t drc, Reg coeff, uint32_t count,
                  uint32_t perspective_ctrl, Reg wcoeff, bool sat, Cc cc) {
    // Vendor BXE 8-byte DITR fetch with scheduled WDF (see captured
    // FFTB-generated Gouraud shader: 04 80 78 <dst> <coeff|pc> <wcf|mode> <count> <flags>).
    auto coff = [](Reg r) { return r.bank == 3u && r.num <= 252u && !(r.num & 3u); }; // pco_isa.py ditr coff / woff
    if (dst.bank != 1u || dst.num > 255u || !coff(coeff) || !coff(wcoeff) || count < 1u || count > 16u ||
        perspective_ctrl > 3u || drc > 1u)
        return 0u;
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0x78, 0x00, 0x00, 0x00, 0x10, 0x08};
    copy_base(out, kBase, 8);
    out[3] = static_cast<uint8_t>(dst.num);
    out[4] = static_cast<uint8_t>(((coeff.num / 4u) << 2u) | (perspective_ctrl & 3u));
    out[5] = static_cast<uint8_t>(((wcoeff.num / 4u) << 2u) | 0u); // pixel mode
    out[6] = static_cast<uint8_t>(((count & 15u) << 4u));
    out[7] = static_cast<uint8_t>(0x08u | ((drc & 1u) << 1u) | (sat ? 1u : 0u));
    out[1] |= static_cast<uint8_t>(static_cast<uint32_t>(cc) & 1u); // control header cc (pco_isa.py:290-311)
    out[2] |= static_cast<uint8_t>(static_cast<uint32_t>(cc) >> 1u);
    return 8;
}

uint32_t enc_max(uint8_t* out, Reg dst, Reg s0, Reg s1) {
    if (!fits(dst, 3, 11) || !fits(s0, 3, 11) || !fits(s1, 2, 8)) return 0u;
    static constexpr uint8_t kBase[16] = {0x68, 0x42, 0xd0, 0x3c, 0xfa, 0x10, 0x87, 0x80,
                                          0xc0, 0x80, 0x10, 0x00, 0x32, 0x80, 0x00, 0xff};
    copy_base(out, kBase, 16);
    put311(out, 16, reg311(dst), kMaxDst311, 5);
    distribute(reg311(s0), kSrc311, 7, 16, out);
    put28(out, 16, s1, kSrc28, 5);
    return 16;
}

uint32_t enc_min(uint8_t* out, Reg dst, Reg s0, Reg s1) {
    if (!fits(dst, 3, 11) || !fits(s0, 3, 11) || !fits(s1, 2, 8)) return 0u;
    static constexpr uint8_t kBase[16] = {0x68, 0x42, 0xd0, 0x3c, 0xf0, 0x11, 0x87, 0x80,
                                          0xc0, 0x80, 0x10, 0x00, 0x32, 0x80, 0x00, 0xff};
    copy_base(out, kBase, 16);
    put311(out, 16, reg311(dst), kMaxDst311, 5);
    distribute(reg311(s0), kSrc311, 7, 16, out);
    put28(out, 16, s1, kSrc28, 5);
    return 16;
}

uint32_t enc_pack_u8888(uint8_t* out, Reg dst, Reg src) {
    if (!fits(dst, 3, 11) || !fits(src, 3, 11)) return 0u;
    static constexpr uint8_t kBase[16] = {0x58, 0x92, 0x06, 0x9c, 0x20, 0x80, 0x00, 0x00,
                                          0x00, 0x2c, 0x80, 0x00, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    distribute(reg311(dst), kDst311, 5, 16, out);
    distribute(reg311(src), kSrc311b, 5, 16, out);
    return 16;
}

uint32_t enc_unpck_u8888(uint8_t* out, Reg dst, Reg src) {
    if (dst.bank != 1u || dst.num > 63u || src.bank != 0u || src.num < 32u || src.num > 35u) return 0u;
    static constexpr uint8_t kBase[16] = {0x38, 0x8a, 0x06, 0x9c, 0x20, 0x20, 0x00, 0x00,
                                          0x00, 0xff, 0xf3, 0xff, 0xff, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    out[5] = static_cast<uint8_t>(src.num); // s0 as enc_unpck encodes o0..o3 (behind the one byte longer header)
    out[8] = static_cast<uint8_t>(0x40u | dst.num);
    return 16;
}

uint32_t enc_mov(uint8_t* out, Reg dst, Reg src, bool olchk) {
    if (!fits(dst, 3, 11) || !fits(src, 3, 11)) return 0u;
    static constexpr uint8_t kBase[16] = {0x48, 0x42, 0xd0, 0x3f, 0x87, 0x80, 0x00, 0x00,
                                          0x00, 0x00, 0x80, 0x00, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    if (olchk) distribute(1u, kOlchk, 1, 16, out);
    distribute(reg311(dst), kDst311, 5, 16, out);
    distribute(reg311(src), kSrc311b, 5, 16, out);
    return 16;
}

uint32_t enc_mov_imm(uint8_t* out, Reg dst, uint32_t imm) {
    if (!fits(dst, 3, 11)) return 0u;
    static constexpr uint8_t kBase[16] = {0x88, 0x92, 0x40, 0x91, 0x00, 0x00, 0x00, 0x00,
                                          0x00, 0x00, 0x80, 0x00, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    distribute(reg311(dst), kDst311, 5, 16, out);
    distribute(imm, kImmRanges, 4, 16, out);
    return 16;
}

uint32_t enc_fma(uint8_t* out, Reg dst, Reg s0, Reg s1, Reg s2, bool sat,
                 bool s0_neg, bool s0_abs) {
    if (!fits(dst, 3, 11) || !fits(s0, 3, 8) || !fits(s1, 2, 8) || !fits(s2, 3, 8)) return 0u;
    static constexpr uint8_t kBase[16] = {0x28, 0x02, 0xd0, 0x00, 0x80, 0x40, 0x80, 0x00,
                                          0x00, 0x00, 0x00, 0x80, 0x00, 0xff, 0xf1, 0xff};
    copy_base(out, kBase, 16);
    if (sat) distribute(1u, kFmaSat, 1, 16, out);
    // Source 0 modifiers occupy free bits in the first FMA encoding word
    // (disassembled by the vendor oracle as fmad ..., s0.neg.abs).
    if (s0_abs) out[2] |= 0x04u;
    if (s0_neg) out[2] |= 0x08u;
    distribute(reg311(dst), kFmaDst, 5, 16, out);
    distribute(reg38(s0), kFmaS0, 6, 16, out);
    distribute(reg28(s1), kFmaS1, 5, 16, out);
    distribute(reg38(s2), kFmaS2, 4, 16, out);
    return 16;
}

uint32_t enc_mul(uint8_t* out, Reg dst, Reg s0, Reg s1, bool sat, bool s0_flr, bool s0_neg, bool s0_abs) {
    if (!fits(dst, 3, 11) || !fits(s0, 3, 11) || !fits(s1, 2, 8)) return 0u;
    static constexpr uint8_t kBase[16] = {0x28, 0x02, 0x40, 0x80, 0xc0, 0x80, 0x00, 0x00,
                                          0x00, 0x80, 0x00, 0xff, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    if (sat) distribute(1u, kMulSat, 1, 16, out);
    // main struct byte 0 low bit: FMUL source-0 floor modifier (s0flr).
    if (s0_flr) out[2] |= 0x01u;
    if (s0_abs) out[2] |= 0x04u; // s0abs, s0neg (pco_isa.py:1107-1108)
    if (s0_neg) out[2] |= 0x08u;
    distribute(reg311(dst), kMulDst, 5, 16, out);
    distribute(reg311(s0), kMulS0, 7, 16, out);
    distribute(reg28(s1), kMulS1, 5, 16, out);
    return 16;
}

uint32_t enc_sngl(uint8_t* out, Reg dst, Reg src, SnglOp op) {
    if (dst.bank > 7u || dst.num > 2047u || src.bank > 7u || src.num > 2047u) return 0u;
    const bool src_short = src.bank <= 1u && src.num <= 63u;
    const bool dst_short = dst.bank <= 1u && dst.num <= 63u;
    const uint32_t src_len = src_short ? 1u : 3u;
    const uint32_t dst_len = dst_short ? 1u : 2u;
    uint32_t total = 2u + 1u + src_len + 1u + 1u + dst_len;
    const bool pad = (total & 1u) != 0u;
    if (pad) ++total;
    if (total > 30u) return 0u;
    for (uint32_t i = 0; i < total; ++i) out[i] = 0u;
    out[0] = static_cast<uint8_t>(0x20u | (total / 2u)); // da=2, length in halfwords
    out[1] = 0x02u;                                      // oporg=p0, w0p=1
    out[2] = static_cast<uint8_t>(0x80u | (static_cast<uint32_t>(op) & 0xfu));
    uint32_t at = 3u;
    if (src_short) {
        out[at] = static_cast<uint8_t>(((src.bank & 1u) << 6u) | (src.num & 0x3fu));
    } else {
        out[at + 0u] = static_cast<uint8_t>(0x80u | ((src.bank & 1u) << 6u) |
                                            (src.num & 0x3fu));
        out[at + 1u] = static_cast<uint8_t>((((src.bank >> 1u) & 3u) << 2u) |
                                            ((src.num >> 6u) & 3u));
        out[at + 2u] = static_cast<uint8_t>((src.num >> 8u) & 7u);
    }
    at += src_len;
    out[at++] = 0u; // upper source (s3 = const0)
    out[at++] = 0u; // iss defaults
    if (dst_short) {
        out[at] = static_cast<uint8_t>(((dst.bank & 1u) << 6u) | (dst.num & 0x3fu));
    } else {
        out[at + 0u] = static_cast<uint8_t>(0x80u | ((dst.bank & 1u) << 6u) |
                                            (dst.num & 0x3fu));
        out[at + 1u] = static_cast<uint8_t>((((dst.bank >> 1u) & 3u) << 2u) |
                                            ((dst.num >> 6u) & 3u) |
                                            (((dst.num >> 8u) & 7u) << 4u));
    }
    at += dst_len;
    if (pad) out[at] = 0xffu;
    return total;
}

namespace {

uint32_t bit_len(uint32_t v) { return v ? 32u - static_cast<uint32_t>(__builtin_clz(v)) : 0u; }

// One field split over pieces (byte, high bit, low bit), most significant piece first (pco_isa.py bit_set pieces)
struct Piece {
    uint8_t byte, hi, lo;
};
template <uint32_t N> void put_field(uint8_t* b, uint32_t v, const Piece (&p)[N]) {
    for (uint32_t i = N; i-- > 0u;) {
        const uint32_t w = p[i].hi - p[i].lo + 1u, m = (1u << w) - 1u;
        b[p[i].byte] = static_cast<uint8_t>((b[p[i].byte] & ~(m << p[i].lo)) | ((v & m) << p[i].lo));
        v >>= w;
    }
}
void put_bit(uint8_t* b, uint32_t byte, uint32_t bit, bool v) {
    b[byte] = static_cast<uint8_t>((b[byte] & ~(1u << bit)) | (v ? 1u << bit : 0u));
}

// I_SRC pieces (pco_isa.py)
constexpr Piece kSbA1[] = {{0, 6, 6}};
constexpr Piece kSA6[] = {{0, 5, 0}};
constexpr Piece kSbA3b1[] = {{1, 3, 2}, {0, 6, 6}};
constexpr Piece kSA11b2[] = {{2, 2, 0}, {1, 1, 0}, {0, 5, 0}};
constexpr Piece kMux2b1[] = {{1, 5, 4}};
constexpr Piece kSbB1[] = {{1, 5, 5}};
constexpr Piece kSB5[] = {{1, 4, 0}};
constexpr Piece kSbA2b2[] = {{2, 4, 4}, {0, 6, 6}};
constexpr Piece kSbB2b2[] = {{2, 3, 3}, {1, 5, 5}};
constexpr Piece kSA7b2[] = {{2, 2, 2}, {0, 5, 0}};
constexpr Piece kSB7b2[] = {{2, 1, 0}, {1, 4, 0}};
constexpr Piece kMux2b2[] = {{2, 6, 5}};
constexpr Piece kSA11b3[] = {{3, 7, 5}, {3, 1, 1}, {2, 2, 2}, {0, 5, 0}};
constexpr Piece kMux3b3[] = {{3, 4, 4}, {2, 6, 5}};
constexpr Piece kSbA3b3[] = {{3, 3, 3}, {2, 4, 4}, {0, 6, 6}};
constexpr Piece kSB8b3[] = {{3, 0, 0}, {2, 1, 0}, {1, 4, 0}};
constexpr Piece kSbC2b3[] = {{3, 7, 6}};
constexpr Piece kSC6b3[] = {{3, 5, 0}};
constexpr Piece kSbC3b4[] = {{4, 7, 7}, {3, 7, 6}};
constexpr Piece kSC8b4[] = {{4, 6, 5}, {3, 5, 0}};
constexpr Piece kMux3b4[] = {{4, 4, 4}, {2, 6, 5}};
constexpr Piece kSbA3b4[] = {{4, 3, 3}, {2, 4, 4}, {0, 6, 6}};
constexpr Piece kSA8b4[] = {{4, 1, 1}, {2, 2, 2}, {0, 5, 0}};
constexpr Piece kSB8b4[] = {{4, 0, 0}, {2, 1, 0}, {1, 4, 0}};
constexpr Piece kSC11b5[] = {{5, 5, 3}, {4, 6, 5}, {3, 5, 0}};
constexpr Piece kSA11b5[] = {{5, 2, 0}, {4, 1, 1}, {2, 2, 2}, {0, 5, 0}};

// A source slot; unset slots fit any form (Mesa pco_igrp_src_variant)
struct Slot {
    bool set = false;
    Reg r{};
    int bank_bits() const { return set ? static_cast<int>(bit_len(r.bank)) : -1; }
    int num_bits() const { return set ? static_cast<int>(bit_len(r.num)) : -1; }
};

// Lower (s0..s2, is0 mux) or upper (s3..s5) sources in their smallest form; mux < 0: none
uint32_t enc_srcs(uint8_t* b, const Slot (&s)[3], int mux, bool upper) {
    const int ab = s[0].bank_bits(), an = s[0].num_bits(), bb = s[1].bank_bits(), bn = s[1].num_bits();
    const int cb = s[2].bank_bits(), cn = s[2].num_bits();
    const int mb = mux < 0 ? -1 : static_cast<int>(bit_len(static_cast<uint32_t>(mux)));
    const uint32_t a = s[0].r.num, ba = s[0].r.bank, bv = s[1].r.num, bbv = s[1].r.bank;
    const uint32_t c = s[2].r.num, bc = s[2].r.bank, m = mux < 0 ? 0u : static_cast<uint32_t>(mux);
    for (uint32_t i = 0; i < 6u; ++i) b[i] = 0u;
    const bool one = bb < 0 && cb < 0, two = cb < 0;
    if (one && ab <= 1 && an <= 6 && mb < 0) {
        put_field(b, ba, kSbA1), put_field(b, a, kSA6);
        return 1u;
    }
    if (one && ab <= 3 && an <= 11 && mb <= 2) {
        put_bit(b, 0, 7, true), put_field(b, ba, kSbA3b1), put_field(b, a, kSA11b2), put_field(b, m, kMux2b1);
        return 3u;
    }
    if (two && ab <= 1 && an <= 6 && bb <= 1 && bn <= 5 && mb < 0) {
        put_bit(b, 0, 7, true), put_bit(b, 1, 7, true);
        put_field(b, ba, kSbA1), put_field(b, a, kSA6), put_field(b, bbv, kSbB1), put_field(b, bv, kSB5);
        return 2u;
    }
    if (two && ab <= 2 && an <= 7 && bb <= 2 && bn <= 7 && mb <= 2) {
        put_bit(b, 0, 7, true), put_bit(b, 1, 7, true), put_bit(b, 1, 6, true);
        put_field(b, ba, kSbA2b2), put_field(b, a, kSA7b2), put_field(b, bbv, kSbB2b2), put_field(b, bv, kSB7b2);
        put_field(b, m, kMux2b2);
        return 3u;
    }
    if (two && ab <= 3 && an <= 11 && bb <= 2 && bn <= 8 && mb <= (upper ? -1 : 3)) {
        put_bit(b, 0, 7, true), put_bit(b, 1, 7, true), put_bit(b, 1, 6, true), put_bit(b, 2, 7, true);
        put_field(b, ba, kSbA3b3), put_field(b, a, kSA11b3), put_field(b, bbv, kSbB2b2), put_field(b, bv, kSB8b3);
        put_field(b, m, kMux3b3);
        return 4u;
    }
    if (ab <= 2 && an <= 7 && bb <= 2 && bn <= 7 && cb <= 2 && cn <= 6 && mb <= 2) {
        put_bit(b, 0, 7, true), put_bit(b, 1, 6, true);
        put_field(b, ba, kSbA2b2), put_field(b, a, kSA7b2), put_field(b, bbv, kSbB2b2), put_field(b, bv, kSB7b2);
        put_field(b, bc, kSbC2b3), put_field(b, c, kSC6b3), put_field(b, m, kMux2b2);
        return 4u;
    }
    // Upper sC: two bank bits, eight index bits
    const int cb_max = upper ? 2 : 3;
    if (ab <= 3 && bb <= 2 && bn <= 8 && cb <= cb_max && mb <= 3 && an <= 11 && cn <= (upper ? 8 : 11)) {
        const bool wide = an > 8 || cn > 8;
        put_bit(b, 0, 7, true), put_bit(b, 1, 6, true), put_bit(b, 2, 7, true), put_bit(b, 4, 2, wide);
        put_field(b, ba, kSbA3b4), put_field(b, bbv, kSbB2b2), put_field(b, bv, kSB8b4);
        if (upper) put_field(b, bc, kSbC2b3);
        else put_field(b, bc, kSbC3b4);
        put_field(b, m, kMux3b4);
        if (wide) {
            put_field(b, a, kSA11b5);
            if (upper) put_field(b, c, kSC8b4);
            else put_field(b, c, kSC11b5);
            return 6u;
        }
        put_field(b, a, kSA8b4), put_field(b, c, kSC8b4);
        return 5u;
    }
    return 0u;
}

// I_DST pieces
constexpr Piece kDbN3[] = {{1, 3, 2}, {0, 6, 6}};
constexpr Piece kDN11[] = {{1, 6, 4}, {1, 1, 0}, {0, 5, 0}};
constexpr Piece kDb0_1[] = {{0, 7, 7}};
constexpr Piece kD0_7[] = {{0, 6, 0}};
constexpr Piece kDb1_1[] = {{1, 6, 6}};
constexpr Piece kD1_6[] = {{1, 5, 0}};
constexpr Piece kDb0_3[] = {{2, 2, 1}, {0, 7, 7}};
constexpr Piece kD0_8[] = {{2, 0, 0}, {0, 6, 0}};
constexpr Piece kDb1_3[] = {{2, 6, 5}, {1, 6, 6}};
constexpr Piece kD1_8[] = {{2, 4, 3}, {1, 5, 0}};
constexpr Piece kD0_11[] = {{3, 2, 0}, {2, 0, 0}, {0, 6, 0}};
constexpr Piece kD1_11[] = {{3, 5, 3}, {2, 4, 3}, {1, 5, 0}};

// Destinations w0 / w1 in their smallest form (Mesa pco_igrp_dest_variant)
uint32_t enc_dsts(uint8_t* b, const Slot& w0, const Slot& w1) {
    for (uint32_t i = 0; i < 4u; ++i) b[i] = 0u;
    if (!w0.set && !w1.set) return 0u;
    if (w0.set != w1.set) {
        const Slot& w = w0.set ? w0 : w1;
        if (w.bank_bits() <= 1 && w.num_bits() <= 6) {
            put_field(b, w.r.bank, kSbA1), put_field(b, w.r.num, kSA6);
            return 1u;
        }
        if (w.bank_bits() > 3 || w.num_bits() > 11) return 0u;
        put_bit(b, 0, 7, true), put_field(b, w.r.bank, kDbN3), put_field(b, w.r.num, kDN11);
        return 2u;
    }
    const int b0 = w0.bank_bits(), n0 = w0.num_bits(), b1 = w1.bank_bits(), n1 = w1.num_bits();
    if (b0 <= 1 && n0 <= 7 && b1 <= 1 && n1 <= 6) {
        put_field(b, w0.r.bank, kDb0_1), put_field(b, w0.r.num, kD0_7);
        put_field(b, w1.r.bank, kDb1_1), put_field(b, w1.r.num, kD1_6);
        return 2u;
    }
    if (b0 > 3 || b1 > 3 || n0 > 11 || n1 > 11) return 0u;
    const bool wide = n0 > 8 || n1 > 8;
    put_bit(b, 1, 7, true), put_bit(b, 2, 7, wide);
    put_field(b, w0.r.bank, kDb0_3), put_field(b, w1.r.bank, kDb1_3);
    if (wide) {
        put_field(b, w0.r.num, kD0_11), put_field(b, w1.r.num, kD1_11);
        return 4u;
    }
    put_field(b, w0.r.num, kD0_8), put_field(b, w1.r.num, kD1_8);
    return 3u;
}

enum Phase : uint32_t { kP0 = 0, kP1 = 1, kP2 = 2, kP2Tst = 3, kP2Mov = 4, kPBackend = 5, kPhases = 6 };
enum Oporg : uint8_t { kOpP0 = 0, kOpP2 = 1, kOpBe = 2, kOpP0P1 = 3, kOpP0P2 = 4, kOpP0P1P2 = 5 };
enum Alu : uint8_t { kAluMain = 0, kAluBitwise = 2, kAluCtrl = 3 };

// Instruction group: header, phases from the backend down, sources, ISS, destinations, word padding (pco_binary.c,
// header pco_isa.py:142-311, decode assist pco_group_instrs.c:27-56). Bitwise groups keep phases 0..2 in kP0..kP2,
// control groups their instruction in kP0 and omit empty source halves.
struct Group {
    Alu alu = kAluMain;
    Oporg oporg = kOpP0;
    uint32_t rpt = 1u, cc = 0u, ctrlop = 0u;
    bool end = false, atom = false, olchk = false, miscctl = false;
    uint8_t instr[kPhases][5]{};
    uint8_t len[kPhases]{};
    Slot lo[3], up[3], w0, w1;
    int mux = -1;
    uint8_t iss = 0;

    // Coefficient, shared and pixel output registers are not reachable from s1 and s4 (pco_internal.h ref_src_map_valid)
    static bool s14(const Slot& s) {
        return !s.set || !(s.r.bank >= 3u || (s.r.bank == 0u && s.r.num >= 32u && s.r.num < 36u));
    }

    uint32_t encode(uint8_t* out) const {
        if (rpt < 1u || rpt > 4u || cc > 3u || !s14(lo[1]) || !s14(up[1])) return 0u;
        const bool ctrl = alu == kAluCtrl;
        const bool brief = alu == kAluMain && !end && !atom && rpt == 1u && cc == 0u;
        uint8_t buf[40]{};
        uint32_t at = brief ? 2u : 3u, da = at, opcnt = 0u;
        for (uint32_t p = kPhases; p-- > 0u;) {
            for (uint32_t i = 0; i < len[p]; ++i) buf[at++] = instr[p][i];
            if (len[p] && p <= kP2) opcnt |= 1u << p;
            if (alu != kAluMain || p > kP1) da += len[p];
        }
        const bool any_lo = lo[0].set || lo[1].set || lo[2].set || mux >= 0, any_up = up[0].set || up[1].set || up[2].set;
        uint32_t n;
        if (!ctrl || any_lo) {
            if (!(n = enc_srcs(buf + at, lo, mux, false))) return 0u;
            at += n;
        }
        if (!ctrl || any_up) {
            if (!(n = enc_srcs(buf + at, up, -1, true))) return 0u;
            at += n;
        }
        if (alu == kAluMain) buf[at++] = iss;
        n = enc_dsts(buf + at, w0, w1);
        if ((w0.set || w1.set) && !n) return 0u;
        at += n;
        if (at & 1u) buf[at++] = 0xffu;
        if (ctrl && !any_lo && !any_up && !w0.set && !w1.set) da = 0u;
        if (at > 32u || da > 15u) return 0u;
        const uint32_t org = alu == kAluBitwise ? opcnt : ctrl ? 0u : uint32_t{oporg};
        buf[0] = static_cast<uint8_t>((da << 4u) | ((at / 2u) & 15u));
        buf[1] = static_cast<uint8_t>((brief ? 0u : 0x80u) | (org << 4u) | (olchk ? 8u : 0u) | (w1.set ? 4u : 0u) |
                                      (w0.set ? 2u : 0u) | (cc & 1u));
        if (ctrl) buf[2] = static_cast<uint8_t>((miscctl ? 0x80u : 0u) | 0x60u | (ctrlop << 1u) | (cc >> 1u));
        else if (!brief)
            buf[2] = static_cast<uint8_t>((end ? 0x80u : 0u) | (uint32_t{alu} << 5u) | (atom ? 8u : 0u) | ((rpt - 1u) << 1u) |
                                          (cc >> 1u));
        for (uint32_t i = 0; i < at; ++i) out[i] = buf[i];
        return at;
    }
};

Slot slot(Reg r) { return Slot{true, r}; }

} // namespace

uint32_t enc_pck(uint8_t* out, Reg dst, Reg src, PckFmt fmt, bool rtz, bool scale, uint32_t rpt) {
    Group g;
    g.oporg = kOpP2, g.rpt = rpt;
    g.instr[kP2][0] = 0x9cu; // sngl, ext0, pck
    g.instr[kP2][1] = static_cast<uint8_t>((rtz ? 0x40u : 0u) | (scale ? 0x20u : 0u) | static_cast<uint32_t>(fmt));
    g.len[kP2] = 2u;
    g.lo[2] = slot(src), g.mux = 5; // is0 = s2 feeds fte, read by pck through is3 (pco_map.py O_PCK)
    g.iss = 0x2cu;                  // is4 = ft2, is3 = fte
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_unpck(uint8_t* out, Reg dst, Reg src, PckFmt fmt, bool scale_rtz, uint32_t rpt) {
    Group g;
    g.rpt = rpt;
    g.instr[kP0][0] = 0x9cu;
    g.instr[kP0][1] = static_cast<uint8_t>((scale_rtz ? 0x20u : 0u) | static_cast<uint32_t>(fmt));
    g.len[kP0] = 2u;
    g.lo[0] = slot(src);
    g.iss = 0x00u; // is4 = ft0
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_imadd64(uint8_t* out, Reg lo, Reg hi, Reg s0, Reg s1, Reg s2, Reg s3) {
    Group g;
    g.instr[kP0][0] = 0xe3u; // int32_64, unsigned, madd64
    g.len[kP0] = 1u;
    g.lo[0] = slot(s0), g.lo[1] = slot(s1), g.lo[2] = slot(s2), g.up[0] = slot(s3);
    g.mux = 1;     // is0 = s3: the high addend
    g.iss = 0xc0u; // is4 = ft0 (low), is5 = fte (high)
    g.w0 = slot(lo), g.w1 = slot(hi);
    return g.encode(out);
}

uint32_t enc_smp(uint8_t* out, const Smp& s) {
    if (s.dim < 1u || s.dim > 3u || s.chans < 1u || s.chans > 4u) return 0u;
    Group g;
    g.oporg = kOpBe;
    uint8_t* const be = g.instr[kPBackend];
    const bool extc = s.integer, exta = true; // EXTA form as the hardware-verified enc_smp2d
    be[0] = static_cast<uint8_t>(0xe4u | (s.fcnorm ? 0x10u : 0u)); // dma smp, DRC 0
    be[1] = static_cast<uint8_t>((extc ? 0x80u : 0u) | (s.dim << 5u) | (exta ? 0x10u : 0u) | ((s.chans - 1u) << 2u) |
                                 static_cast<uint32_t>(s.lod));
    be[2] = static_cast<uint8_t>((s.pplod ? 0x80u : 0u) | (s.nncoords ? 0x08u : 0u) | (s.soo ? 0x02u : 0u) |
                                 (s.tao ? 0x01u : 0u));
    be[3] = extc ? 0x80u : 0u;
    be[4] = s.integer ? 0x02u : 0u;
    g.len[kPBackend] = static_cast<uint8_t>(extc ? 5u : exta ? 3u : 2u);
    g.lo[0] = slot(s.image), g.lo[1] = slot(s.data), g.lo[2] = slot(s.sampler);
    g.up[0] = slot(const_reg(0)), g.up[1] = slot(s.dst);
    return g.encode(out);
}

namespace {

// Main ALU phase bytes (pco_isa.py:916-1646): main_op b7:5, ext0 b4
constexpr uint8_t kMbyp = 0x87u;                                  // sngl byp
constexpr uint8_t kPckZero[2] = {0x9cu, 30u};                     // sngl pck, format zero
uint8_t movc(uint32_t w0, uint32_t w1) { return static_cast<uint8_t>(0xc0u | (w1 << 2u) | w0); } // ft0 ft1 ft2 fte
// tst: op[2:0] b3:1, pwen b0; ext byte type b7:5, p2end b4, op[3] b0. Returns the length.
uint32_t tst(uint8_t* b, TstOp op, TstType t, bool p2end, bool pwen) {
    const uint32_t o = static_cast<uint32_t>(op);
    const bool ext = o > 7u || t != TstType::kF32 || p2end;
    b[0] = static_cast<uint8_t>(0xe0u | (ext ? 0x10u : 0u) | ((o & 7u) << 1u) | (pwen ? 1u : 0u));
    b[1] = static_cast<uint8_t>((static_cast<uint32_t>(t) << 5u) | (p2end ? 0x10u : 0u) | (o >> 3u));
    return ext ? 2u : 1u;
}
// is0 mux values (pco_isa.py I_SRC is0: s0 s3 s4 s5 s1 s2)
constexpr int kMuxS1 = 4;
constexpr Reg kConstTrue = {0u, 143u}; // 0xffffffff (pco_const_imms.c)

// p0 mbyp ft0 = s0, p1 mbyp ft1 = s3, then the phase 2 test and move (pco_map.py O_MIN, O_BCMP, O_BCSEL)
Group two_src_test(Reg a, Reg b) {
    Group g;
    g.oporg = kOpP0P1P2;
    g.instr[kP0][0] = kMbyp, g.len[kP0] = 1u;
    g.instr[kP1][0] = kMbyp, g.len[kP1] = 1u;
    g.lo[0] = slot(a), g.up[0] = slot(b);
    return g;
}

Group ctrl_group(uint32_t ctrlop) {
    Group g;
    g.alu = kAluCtrl, g.ctrlop = ctrlop;
    return g;
}

} // namespace

uint32_t enc_mbyp(uint8_t* out, Reg dst, Reg src, Cc cc) {
    Group g;
    g.cc = static_cast<uint32_t>(cc);
    g.instr[kP0][0] = kMbyp, g.len[kP0] = 1u;
    g.lo[0] = slot(src);
    g.iss = 0x00u; // is4 = ft0
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_movi32(uint8_t* out, Reg dst, uint32_t imm, Cc cc) {
    Group g;
    g.alu = kAluBitwise, g.cc = static_cast<uint32_t>(cc);
    uint8_t* b = g.instr[kP0];
    b[0] = 0x13u; // count byp, bitmask immediate byp32: ft1 = imm32
    b[1] = static_cast<uint8_t>(imm), b[2] = static_cast<uint8_t>(imm >> 8u);
    b[3] = static_cast<uint8_t>(imm >> 16u), b[4] = static_cast<uint8_t>(imm >> 24u);
    g.len[kP0] = 5u;
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_ctrl_nop(uint8_t* out, bool end, Cc cc) {
    Group g = ctrl_group(7u);
    g.miscctl = end, g.cc = static_cast<uint32_t>(cc);
    g.len[kP0] = 1u;
    return g.encode(out);
}

uint32_t enc_br(uint8_t* out, int32_t rel, Bpred bp, Cc cc) {
    if (rel & 1) return 0u;
    Group g = ctrl_group(0u);
    g.cc = static_cast<uint32_t>(cc);
    const uint32_t v = static_cast<uint32_t>(rel);
    uint8_t* b = g.instr[kP0];
    b[0] = static_cast<uint8_t>(static_cast<uint32_t>(bp) << 2u); // link 0, abs 0
    b[1] = static_cast<uint8_t>(v & 0xfeu), b[2] = static_cast<uint8_t>(v >> 8u);
    b[3] = static_cast<uint8_t>(v >> 16u), b[4] = static_cast<uint8_t>(v >> 24u);
    g.len[kP0] = 5u;
    return g.encode(out);
}

uint32_t enc_cnd(uint8_t* out, CndOp op, Reg emc, Reg src, uint32_t adjust, Pcnd pcnd, const Reg* s2) {
    if (adjust > 3u || (op == CndOp::kSm) != (s2 != nullptr)) return 0u;
    Group g = ctrl_group(3u);
    g.cc = static_cast<uint32_t>(Cc::kAlways);
    const uint32_t pc = op == CndOp::kEnd ? 0u : static_cast<uint32_t>(pcnd); // cndend has no predicate (pco_map.h cndend)
    g.instr[kP0][0] = static_cast<uint8_t>((adjust << 5u) | (pc << 3u) | static_cast<uint32_t>(op));
    g.len[kP0] = 1u;
    g.lo[0] = slot(src);
    if (s2) g.lo[2] = slot(*s2);
    g.up[0] = slot(const_reg(0));
    g.w0 = slot(emc);
    return g.encode(out);
}

uint32_t enc_imadd32(uint8_t* out, Reg dst, Reg s0, Reg s1, Reg s2, const IntMods& m) {
    Group g;
    const bool ext = m.s0neg || m.s0abs;
    g.instr[kP0][0] = static_cast<uint8_t>(0xe2u | (ext ? 0x10u : 0u) | (m.sgn ? 8u : 0u) | (m.s2neg ? 4u : 0u)); // madd32
    g.instr[kP0][1] = static_cast<uint8_t>((m.s0neg ? 0x10u : 0u) | (m.s0abs ? 4u : 0u));
    g.len[kP0] = ext ? 2u : 1u;
    g.lo[0] = slot(s0), g.lo[1] = slot(s1), g.lo[2] = slot(s2);
    g.iss = 0x00u; // is4 = ft0
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_add64_32(uint8_t* out, Reg lo, Reg hi, Reg s0, Reg s1, Reg s2) {
    Group g;
    g.instr[kP0][0] = 0xe0u; // int32_64 add6432, unsigned
    g.len[kP0] = 1u;
    g.lo[0] = slot(s0), g.lo[1] = slot(s1), g.lo[2] = slot(s2);
    g.iss = 0xc0u; // is4 = ft0, is5 = fte
    g.w0 = slot(lo), g.w1 = slot(hi);
    return g.encode(out);
}

uint32_t enc_minmax(uint8_t* out, Reg dst, Reg a, Reg b, bool max, TstType t) {
    Group g = two_src_test(a, b);
    g.len[kP2Tst] = static_cast<uint8_t>(tst(g.instr[kP2Tst], max ? TstOp::kG : TstOp::kL, t, true, false));
    g.instr[kP2Mov][0] = movc(0u, 0u), g.len[kP2Mov] = 1u; // ftt ? ft0 : is4
    g.iss = 0x10u;                                         // is1 = ft0, is2 = ft1, is4 = ft1
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_fceil(uint8_t* out, Reg dst, Reg src) {
    Group g;
    g.oporg = kOpP0P1P2;
    g.instr[kP0][0] = g.instr[kP1][0] = 0x01u; // fadd, s0 floored: ft0 = flr(s0) + 1, ft1 = flr(s3) + -0
    g.len[kP0] = g.len[kP1] = 1u;
    g.len[kP2Tst] = static_cast<uint8_t>(tst(g.instr[kP2Tst], TstOp::kE, TstType::kF32, true, false));
    g.instr[kP2Mov][0] = movc(1u, 0u), g.len[kP2Mov] = 1u; // s0 == ft1 ? ft1 : is4 (ft0)
    g.lo[0] = slot(src), g.lo[1] = slot(const_reg(64));
    g.up[0] = slot(src), g.up[1] = slot(const_reg(141));
    g.mux = 0;
    g.iss = 0x01u; // is1 = fte, is2 = ft1, is4 = ft0
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_bcmp(uint8_t* out, Reg dst, Reg a, Reg b, TstOp op, TstType t) {
    Group g = two_src_test(a, b);
    g.len[kP2Tst] = static_cast<uint8_t>(tst(g.instr[kP2Tst], op, t, false, false));
    g.instr[kP2][0] = kPckZero[0], g.instr[kP2][1] = kPckZero[1], g.len[kP2] = 2u;
    g.instr[kP2Mov][0] = movc(3u, 0u), g.len[kP2Mov] = 1u; // ftt ? fte (~0) : is4 (ft2 = 0)
    g.lo[1] = slot(kConstTrue), g.mux = kMuxS1;
    g.iss = 0x20u; // is1 = ft0, is2 = ft1, is4 = ft2
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_bcsel(uint8_t* out, Reg dst, Reg cond, Reg a, Reg b) {
    Group g = two_src_test(a, b);
    g.len[kP2Tst] = static_cast<uint8_t>(tst(g.instr[kP2Tst], TstOp::kZ, TstType::kU32, true, false));
    g.instr[kP2Mov][0] = movc(1u, 0u), g.len[kP2Mov] = 1u; // cond == 0 ? ft1 : is4 (ft0)
    g.lo[1] = slot(cond), g.mux = kMuxS1;
    g.iss = 0x01u; // is1 = fte, is4 = ft0
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_tstz_p0(uint8_t* out, Reg src, TstType t) {
    Group g;
    g.oporg = kOpP0P2;
    g.instr[kP0][0] = kMbyp, g.len[kP0] = 1u;
    g.len[kP2Tst] = static_cast<uint8_t>(tst(g.instr[kP2Tst], TstOp::kZ, t, false, true));
    g.instr[kP2][0] = kPckZero[0], g.instr[kP2][1] = kPckZero[1], g.len[kP2] = 2u;
    g.instr[kP2Mov][0] = movc(3u, 0u), g.len[kP2Mov] = 1u;
    g.lo[0] = slot(src), g.lo[1] = slot(kConstTrue), g.mux = kMuxS1;
    g.iss = 0x20u; // is1 = ft0, is4 = ft2
    return g.encode(out);
}

uint32_t enc_fds(uint8_t* out, Reg dst, Reg src, bool y) {
    Group g;
    g.instr[kP0][0] = static_cast<uint8_t>(y ? 0x8bu : 0x8au); // sngl dsxf / dsyf: per row / column of the quad
    g.len[kP0] = 1u;
    g.lo[0] = slot(src);
    g.iss = 0x00u; // is4 = ft0
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_logical(uint8_t* out, Reg dst, Reg a, Reg b, LogicOp op) {
    Group g;
    g.alu = kAluBitwise;
    g.instr[kP0][0] = 0x02u; // count s2 byp, bitmask byp, shift1 byp: ft2 = s2
    g.instr[kP1][0] = static_cast<uint8_t>(0x40u | static_cast<uint32_t>(op)); // ft4 = ft2 op s3
    g.len[kP0] = g.len[kP1] = 1u;
    g.lo[2] = slot(a), g.up[0] = slot(b);
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_shift(uint8_t* out, Reg dst, Reg v, Reg n, ShiftOp op) {
    Group g;
    g.alu = kAluBitwise;
    g.instr[kP0][0] = 0x02u;                                   // ft1 = s1
    g.instr[kP2][0] = static_cast<uint8_t>(op);                // ft5 = ft4 (ft1) shifted by s4
    g.len[kP0] = g.len[kP2] = 1u;
    g.lo[1] = slot(v), g.up[1] = slot(n);
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_ld(uint8_t* out, Reg dst, Reg addr, uint32_t chans, uint32_t drc) {
    if (chans < 1u || chans > 16u || drc > 1u) return 0u;
    Group g;
    g.oporg = kOpBe;
    uint8_t* b = g.instr[kPBackend];
    b[0] = static_cast<uint8_t>(0xf1u | (drc << 3u)); // dma ld, immbl
    b[1] = static_cast<uint8_t>(((chans & 7u) << 2u)); // srcseladd s0, burstlen[2:0], cache normal
    b[2] = static_cast<uint8_t>((chans >> 3u) & 1u);   // burstlen[3] (16 wraps to 0)
    g.len[kPBackend] = 3u;
    g.lo[0] = slot(addr), g.up[0] = slot(dst);
    return g.encode(out);
}

uint32_t enc_st32(uint8_t* out, Reg data, Reg addr_data, uint32_t chans, uint32_t drc) {
    if (chans < 1u || chans > 16u || drc > 1u) return 0u;
    Group g;
    g.oporg = kOpBe;
    uint8_t* b = g.instr[kPBackend];
    b[0] = static_cast<uint8_t>(0xf2u | (drc << 3u));         // dma st, immbl
    b[1] = static_cast<uint8_t>(0x60u | ((chans & 7u) << 2u)); // srcseladd s3, write through
    b[2] = static_cast<uint8_t>(0x08u | ((chans >> 3u) & 1u)); // srcseldata s0, dsize 32 bit
    g.len[kPBackend] = 3u;
    g.lo[0] = slot(data), g.up[0] = slot(addr_data);
    return g.encode(out);
}

uint32_t enc_atomic(uint8_t* out, Reg dst, Reg addr_data, DmaAtom op, uint32_t drc) {
    if (drc > 1u) return 0u;
    Group g;
    g.oporg = kOpBe;
    uint8_t* b = g.instr[kPBackend];
    b[0] = static_cast<uint8_t>(0xe5u | (drc << 3u));             // dma atomic
    b[1] = static_cast<uint8_t>(static_cast<uint32_t>(op) << 4u); // srcsel s0
    b[2] = 3u;                                                    // dstsel s3
    g.len[kPBackend] = 3u;
    g.lo[0] = slot(addr_data), g.up[0] = slot(dst);
    return g.encode(out);
}

uint32_t enc_alphaf(uint8_t* out, Reg s0, Reg s1, Reg s2, Cc cc) {
    Group g;
    g.oporg = kOpBe, g.cc = static_cast<uint32_t>(cc);
    g.instr[kPBackend][0] = 0x82u; // vistest atst, no predicate write, ifb 0
    g.len[kPBackend] = 1u;
    g.lo[0] = slot(s0), g.lo[1] = slot(s1), g.lo[2] = slot(s2);
    return g.encode(out);
}

namespace {

constexpr uint32_t kMaxIrTemps = 64u;
constexpr uint32_t kMaxTempRegs = 240u;

} // namespace

uint8_t take_free_run(uint8_t* pool, uint32_t& n, uint32_t next_temp, uint32_t count) {
    bool fr[kMaxTempRegs]{};
    for (uint32_t i = 0; i < n; ++i) fr[pool[i]] = true;
    for (uint32_t t = 0, run = 0; t < next_temp; ++t) {
        run = fr[t] ? run + 1u : 0u;
        if (run < count) continue;
        const uint32_t base = t + 1u - count;
        uint32_t k = 0;
        for (uint32_t i = 0; i < n; ++i)
            if (pool[i] < base || pool[i] > t) pool[k++] = pool[i];
        n = k;
        return static_cast<uint8_t>(base);
    }
    return 0xffu;
}

namespace {

// Code buffer of a program under construction
struct Sink {
    gpu::Vec<uint8_t>& code;
    uint32_t cap;
    const char* why = nullptr;
    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }
    uint32_t size() const { return static_cast<uint32_t>(code.size()); }
    bool put(const uint8_t* b, uint32_t n) {
        if (!n) return fail("instruction operands out of range");
        if (size() + n > cap) return fail("shader code too large");
        return code.append(b, n) || fail("out of memory");
    }
    // Pad to a 16-byte boundary with 0xff
    bool pad16() {
        static const uint8_t ff[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                       0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        const uint32_t n = (16u - (size() & 15u)) & 15u;
        return !n || put(ff, n);
    }
};

// Structured control flow after Mesa pco_cf.c: a per instance execution mask count (emc) in a temp, updated by cnd
// groups at every instance, and branches over sections no instance runs. Break and continue raise the count of their
// instances to the if levels to leave plus 2 or 1, taken from the integer constant registers.
class Flow {
public:
    bool begin(Sink& s, Reg emc) {
        emc_ = emc;
        uint8_t b[16];
        return s.put(b, enc_cnd(b, CndOp::kSt, emc_, const_reg(0), 1u, Pcnd::kAlways));
    }
    bool open() const { return st_.size() != 0; }

    bool if_(Sink& s, Reg cond) {
        uint8_t b[32];
        Frame f{false, false, 0u, 0u, 0u};
        if (!s.put(b, enc_tstz_p0(b, cond, TstType::kU32)) ||
            !s.put(b, enc_cnd(b, CndOp::kSt, emc_, emc_, 1u, Pcnd::kP0False)) || !fwd(s, f.skip))
            return false;
        if (!st_.push(f)) return s.fail("out of memory");
        ++nest_;
        return true;
    }
    bool else_(Sink& s) {
        if (!open() || st_.back().loop || st_.back().has_else) return s.fail("unmatched else");
        Frame& f = st_.back();
        uint8_t b[16];
        if (!land(s, f.skip) || !s.put(b, enc_cnd(b, CndOp::kEf, emc_, emc_, 1u, Pcnd::kAlways))) return false;
        f.has_else = true;
        return fwd(s, f.skip);
    }
    bool endif(Sink& s) {
        if (!open() || st_.back().loop) return s.fail("unmatched endif");
        uint8_t b[16];
        if (!land(s, st_.back().skip) || !s.put(b, enc_cnd(b, CndOp::kEnd, emc_, emc_, 1u, Pcnd::kAlways))) return false;
        st_.pop();
        --nest_;
        return true;
    }
    bool loop(Sink& s) {
        uint8_t b[16];
        Frame f{true, false, nest_, 0u, 0u};
        if (!s.put(b, enc_cnd(b, CndOp::kSt, emc_, emc_, 2u, Pcnd::kAlways)) || !fwd(s, f.skip)) return false;
        f.head = s.size();
        if (!st_.push(f)) return s.fail("out of memory");
        nest_ = 0u;
        return true;
    }
    bool brk(Sink& s, bool cont) {
        uint32_t i = static_cast<uint32_t>(st_.size());
        while (i && !st_[i - 1u].loop) --i;
        if (!i) return s.fail("break outside a loop");
        if (nest_ + 2u > 31u) return s.fail("control flow nested too deep");
        const Reg val = const_reg(static_cast<uint16_t>(nest_ + (cont ? 1u : 2u)));
        uint8_t b[16];
        return s.put(b, enc_cnd(b, CndOp::kSm, emc_, emc_, 0u, Pcnd::kAlways, &val));
    }
    bool endloop(Sink& s) {
        if (!open() || !st_.back().loop) return s.fail("unmatched endloop");
        const Frame f = st_.back();
        uint8_t b[16];
        // Continue target, then the loop test; instances still running branch back
        if (!s.put(b, enc_cnd(b, CndOp::kEnd, emc_, emc_, 1u, Pcnd::kAlways)) ||
            !s.put(b, enc_cnd(b, CndOp::kSt, emc_, emc_, 1u, Pcnd::kAlways)) || !land(s, f.skip) ||
            !s.put(b, enc_cnd(b, CndOp::kLt, emc_, emc_, 2u, Pcnd::kAlways)))
            return false;
        const int32_t back = static_cast<int32_t>(f.head) - static_cast<int32_t>(s.size());
        if (!s.put(b, enc_br(b, back, Bpred::kCc, Cc::kPeP0))) return false;
        nest_ = f.nest;
        st_.pop();
        return true;
    }

private:
    struct Frame {
        bool loop, has_else;
        uint32_t nest, skip, head; // enclosing if levels of a loop, forward branch to land, loop body start
    };
    Reg emc_{};
    uint32_t nest_ = 0u;
    gpu::Vec<Frame> st_;

    // Forward branch taken when no instance runs, landed later
    static bool fwd(Sink& s, uint32_t& at) {
        at = s.size();
        uint8_t b[16];
        return s.put(b, enc_br(b, 0, Bpred::kAllInst));
    }
    static bool land(Sink& s, uint32_t at) {
        uint8_t b[16];
        const uint32_t n = enc_br(b, static_cast<int32_t>(s.size() - at), Bpred::kAllInst);
        if (!n) return s.fail("branch out of range");
        for (uint32_t i = 0; i < n; ++i) s.code[at + i] = b[i];
        return true;
    }
};

// Whether the IR uses structured control flow
bool has_flow(const gpu::shader::Module& ir) {
    for (const gpu::shader::Inst& i : ir.code)
        if (i.op == gpu::shader::Op::kIf || i.op == gpu::shader::Op::kLoop) return true;
    return false;
}

// Source of an op that is no float op: neg and abs do not apply (gpu/core/shader/ir.h Src)
gpu::shader::Src int_src(const gpu::shader::Inst& ins, uint32_t k) {
    gpu::shader::Src s = ins.src[k];
    if (gpu::shader::op_info(ins.op).cls != gpu::shader::OpClass::kF) s.neg = s.abs = false;
    return s;
}

// Whether writing the destination components in order overwrites a temp component a later one still reads
bool dst_hazard(const gpu::shader::Inst& ins) {
    if (ins.dst.file != gpu::shader::File::kTemp) return false;
    const uint32_t ns = gpu::shader::op_info(ins.op).srcs;
    for (uint32_t k = 0; k < ns && k < 3u; ++k) {
        const gpu::shader::Src& s = ins.src[k];
        if (s.file != gpu::shader::File::kTemp || s.index != ins.dst.index) continue;
        uint32_t written = 0u;
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(ins.dst.mask & (1u << c))) continue;
            if (written >> gpu::shader::swz_comp(s.swizzle, static_cast<uint8_t>(c)) & 1u) return true;
            written |= 1u << c;
        }
    }
    return false;
}

// kRet is accepted as the end of the program only
bool trailing_ret(const gpu::shader::Module& ir, size_t pc) {
    for (size_t q = pc + 1u; q < ir.code.size(); ++q)
        if (ir.code[q].op != gpu::shader::Op::kNop && ir.code[q].op != gpu::shader::Op::kRet) return false;
    return true;
}

// One component of an integer, comparison, select or derivative op on registers after the Mesa NIR translation
// (pco_trans_nir.c:3700-4000); 0 if op is none of them. Operands that go to s1 or s4 must be temps or constants.
uint32_t enc_scalar(uint8_t* b, gpu::shader::Op op, Reg d, Reg x, Reg y, Reg z) {
    using O = gpu::shader::Op;
    const Reg k0 = const_reg(0), k1 = const_reg(1);
    switch (op) {
    case O::kIAdd: return enc_imadd32(b, d, x, k1, y);
    case O::kISub: return enc_imadd32(b, d, x, k1, y, {false, false, false, true});
    case O::kIMul: return enc_imadd32(b, d, x, y, k0);
    case O::kINeg: return enc_imadd32(b, d, x, k1, k0, {true, true, false, false});
    case O::kIAbs: return enc_imadd32(b, d, x, k1, k0, {true, false, true, false});
    case O::kIMin: return enc_minmax(b, d, x, y, false, TstType::kS32);
    case O::kIMax: return enc_minmax(b, d, x, y, true, TstType::kS32);
    case O::kUMin: return enc_minmax(b, d, x, y, false, TstType::kU32);
    case O::kUMax: return enc_minmax(b, d, x, y, true, TstType::kU32);
    case O::kAnd: return enc_logical(b, d, x, y, LogicOp::kAnd);
    case O::kOr: return enc_logical(b, d, x, y, LogicOp::kOr);
    case O::kXor: return enc_logical(b, d, x, y, LogicOp::kXor);
    case O::kNot: return enc_logical(b, d, x, k0, LogicOp::kXnor);
    case O::kShl: return enc_shift(b, d, x, y, ShiftOp::kLsl);
    case O::kIShr: return enc_shift(b, d, x, y, ShiftOp::kAsr);
    case O::kUShr: return enc_shift(b, d, x, y, ShiftOp::kShr);
    case O::kSlt: return enc_bcmp(b, d, x, y, TstOp::kL, TstType::kF32);
    case O::kSle: return enc_bcmp(b, d, x, y, TstOp::kLe, TstType::kF32);
    case O::kSeq: return enc_bcmp(b, d, x, y, TstOp::kE, TstType::kF32);
    case O::kSne: return enc_bcmp(b, d, x, y, TstOp::kNe, TstType::kF32);
    case O::kSge: return enc_bcmp(b, d, x, y, TstOp::kGe, TstType::kF32);
    case O::kSgt: return enc_bcmp(b, d, x, y, TstOp::kG, TstType::kF32);
    case O::kILt: return enc_bcmp(b, d, x, y, TstOp::kL, TstType::kS32);
    case O::kIGe: return enc_bcmp(b, d, x, y, TstOp::kGe, TstType::kS32);
    case O::kIEq: return enc_bcmp(b, d, x, y, TstOp::kE, TstType::kU32);
    case O::kINe: return enc_bcmp(b, d, x, y, TstOp::kNe, TstType::kU32);
    case O::kULt: return enc_bcmp(b, d, x, y, TstOp::kL, TstType::kU32);
    case O::kUGe: return enc_bcmp(b, d, x, y, TstOp::kGe, TstType::kU32);
    case O::kSel: return enc_bcsel(b, d, x, y, z);
    case O::kDdx: return enc_fds(b, d, x, false);
    case O::kDdy: return enc_fds(b, d, x, true);
    default: return 0u;
    }
}

bool is_scalar_op(gpu::shader::Op op) {
    uint8_t b[40];
    return enc_scalar(b, op, temp(0), temp(0), temp(0), temp(0)) != 0u;
}


struct Compiler {
    const gpu::shader::Module& ir;
    FragProgram& out;
    const FragBlend* blends; // per colour target
    FragBlend blend{};       // of the target whose epilogue is emitted
    const FragConsts* consts = nullptr;
    uint8_t temp_map[kMaxIrTemps][4]{};
    uint32_t temp_last_use[kMaxIrTemps][4]{};
    uint8_t free_pool[kMaxTempRegs]{};
    uint32_t free_count = 0;
    static constexpr uint32_t kImmCacheSize = 16u;
    uint32_t imm_cache_bits[kImmCacheSize]{};
    uint8_t imm_cache_reg[kImmCacheSize]{};
    uint32_t imm_cache_n = 0;
    bool in_control_flow = false;
    bool w_stored = false; // a perspective load stored 1 / W outside control flow
    bool input_loaded[4][4]{};
    uint8_t input_temp[4][4]{};
    uint32_t next_temp = 4;
    uint32_t num_targets = 1;
    // output slots: colour targets 0..3 and the second colour of dual-source blending (Sem::kColor1)
    static constexpr uint32_t kMaxOutputs = kMaxColorTargets + 1u;
    uint32_t out_written[kMaxOutputs]{};
    uint8_t out_tbase[kMaxOutputs]{}; // first of the slot's four temps
    int8_t target_slot[kMaxColorTargets] = {-1, -1, -1, -1};
    int32_t src1_slot = -1;
    uint8_t out_reg[kMaxColorTargets]{};
    bool failed = false;
    uint8_t one_tmp = 0xffu, zero_tmp = 0xffu;
    static constexpr uint32_t kBlendConstCache = 8u;
    uint32_t blend_const_bits[kBlendConstCache]{};
    uint8_t blend_const_tmp[kBlendConstCache]{};
    uint32_t blend_const_n = 0;

    bool init() {
        for (uint32_t i = 0; i < kMaxIrTemps; ++i) {
            for (uint32_t c = 0; c < 4u; ++c) {
                temp_last_use[i][c] = 0u;
                temp_map[i][c] = 0xffu;
            }
        }
        for (uint32_t i = 0; i < 4u; ++i)
            for (uint32_t c = 0; c < 4u; ++c) input_temp[i][c] = 0xffu;
        // Per-channel liveness: track the last PC each (temp, channel) is read,
        // extending loop-carried uses to the end of the enclosing loop.
        // Uses inside loops live to the end of the outermost loop
        uint32_t loop_depth = 0u, loop_end = 0u;
        for (uint32_t pc = 0; pc < ir.code.size(); ++pc) {
            const auto& ins = ir.code[pc];
            if (ins.op == gpu::shader::Op::kLoop && loop_depth++ == 0u) {
                uint32_t d = 1u;
                loop_end = static_cast<uint32_t>(ir.code.size());
                for (uint32_t q = pc + 1u; q < ir.code.size(); ++q) {
                    if (ir.code[q].op == gpu::shader::Op::kLoop) ++d;
                    else if (ir.code[q].op == gpu::shader::Op::kEndLoop && --d == 0u) {
                        loop_end = q + 1u;
                        break;
                    }
                }
            } else if (ins.op == gpu::shader::Op::kEndLoop && loop_depth > 0u) {
                --loop_depth;
            }
            const uint32_t live_until = loop_depth > 0u ? loop_end : (pc + 1u);
            for (uint32_t s = 0; s < 3u; ++s) {
                if (ins.src[s].file == gpu::shader::File::kTemp && ins.src[s].index < kMaxIrTemps) {
                    const uint32_t ti = ins.src[s].index;
                    for (uint32_t c = 0; c < 4u; ++c) {
                        const uint32_t lane = gpu::shader::swz_comp(ins.src[s].swizzle, static_cast<uint8_t>(c));
                        if (lane < 4u && live_until > temp_last_use[ti][lane])
                            temp_last_use[ti][lane] = live_until;
                    }
                }
            }
        }
        return true;
    }

    uint8_t kill_t = 0xffu;
    bool hazard_ = false;     // components go to hz_tmp_ first, see dst_hazard()
    uint8_t hz_tmp_[4]{};

    // Copies the components computed aside into the destination temp
    bool finish_hazard(const gpu::shader::Dst& d) {
        hazard_ = false;
        for (uint32_t c = 0; c < 4u; ++c) {
            if (hz_tmp_[c] == 0xffu) continue;
            uint8_t& slot = temp_map[d.index][c];
            if (slot == 0xffu && (slot = alloc_temp()) == 0xffu) return false;
            uint8_t b[16];
            if (!emit(b, enc_mov(b, temp(slot), temp(hz_tmp_[c])))) return false;
            if (free_count < kMaxTempRegs) free_pool[free_count++] = hz_tmp_[c];
        }
        return true;
    }

    // Integer, comparison, select and derivative ops, component by component
    bool emit_scalar(const gpu::shader::Inst& ins) {
        const uint32_t ns = gpu::shader::op_info(ins.op).srcs;
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(ins.dst.mask & (1u << c))) continue;
            Reg s[3] = {temp(0), temp(0), temp(0)}, dreg{};
            bool to_int = false;
            for (uint32_t k = 0; k < ns && k < 3u; ++k)
                if (!resolve_src(int_src(ins, k), c, s[k]) || !to_temp(s[k], s[k])) return false;
            if (!resolve_dst(ins.dst, c, false, dreg, to_int)) return false;
            uint8_t buf[40];
            if (!emit_u(buf, enc_scalar(buf, ins.op, dreg, s[0], s[1], s[2]), "operand register")) return false;
            if (!finish_dst(ins.dst, c, false, dreg, to_int)) return false;
        }
        return true;
    }

    void fail(const char* why) {
        if (!failed) {
            failed = true;
            out.why = why;
        }
    }

    uint8_t alloc_temp() {
        if (free_count > 0u) return free_pool[--free_count];
        if (next_temp >= kMaxTempRegs) {
            fail("too many temps");
            return 0xffu;
        }
        return static_cast<uint8_t>(next_temp++);
    }

    uint8_t alloc_temp_contiguous(uint32_t count) {
        const uint8_t run = take_free_run(free_pool, free_count, next_temp, count);
        return run != 0xffu ? run : bump_temps(count);
    }

    // A group at next_temp, behind every temp in use
    uint8_t bump_temps(uint32_t count) {
        if (next_temp + count > kMaxTempRegs) {
            fail("too many temps");
            return 0xffu;
        }
        const uint8_t base = static_cast<uint8_t>(next_temp);
        next_temp += count;
        return base;
    }

    // After each IR instruction every temp from pool_base on that holds neither an IR value nor a cached value is free
    uint32_t pool_base = kMaxTempRegs;
    void recycle_scratch() {
        bool pinned[kMaxTempRegs]{};
        auto pin = [&](uint8_t t) {
            if (t < kMaxTempRegs) pinned[t] = true;
        };
        for (uint32_t i = 0; i < kMaxIrTemps; ++i)
            for (uint32_t c = 0; c < 4u; ++c) pin(temp_map[i][c]);
        for (uint32_t i = 0; i < 4u; ++i)
            for (uint32_t c = 0; c < 4u; ++c)
                if (input_loaded[i][c]) pin(input_temp[i][c]);
        for (uint32_t i = 0; i < imm_cache_n; ++i) pin(imm_cache_reg[i]);
        for (uint32_t i = 0; i < blend_const_n; ++i) pin(blend_const_tmp[i]);
        pin(one_tmp), pin(zero_tmp), pin(kill_t);
        free_count = 0;
        for (uint32_t t = next_temp; t-- > pool_base;)
            if (!pinned[t]) free_pool[free_count++] = static_cast<uint8_t>(t);
    }

    void reclaim_dead_temps(uint32_t pc) {
        const uint32_t end_pc = pc + 1u;
        for (uint32_t i = 0; i < ir.temps && i < kMaxIrTemps; ++i) {
            for (uint32_t c = 0; c < 4u; ++c) {
                if (temp_last_use[i][c] == end_pc && temp_map[i][c] != 0xffu &&
                    free_count < kMaxTempRegs) {
                    free_pool[free_count++] = temp_map[i][c];
                    temp_map[i][c] = 0xffu;
                }
            }
        }
    }

    bool emit(const uint8_t* bytes, uint32_t n) {
        if (!n || out.bytes() + n > FragProgram::kMaxBytes || !out.code.append(bytes, n)) {
            fail("fragment code too large");
            return false;
        }
        return true;
    }

    uint16_t coeff_index(uint32_t input, uint32_t vcomp) const {
        if (out.perspective)
            return static_cast<uint16_t>(4u + 16u * input + 4u * vcomp);
        return static_cast<uint16_t>(16u * input + 4u * vcomp);
    }

    bool load_input_component(uint32_t input, uint32_t vcomp, Reg& result) {
        if (input >= 4u || vcomp >= 4u) {
            fail("bad varying input");
            return false;
        }
        out.uses_varying = true;
        // Caches are filled outside control flow only: a section no instance runs is branched over
        if (!input_loaded[input][vcomp]) {
            const uint8_t t = alloc_temp();
            if (t == 0xffu) return false;
            uint8_t ins[16];
            const uint16_t cidx = coeff_index(input, vcomp);
            const uint32_t pctrl = persp_ctl(input, vcomp);
            uint32_t n = enc_ditr(ins, temp(t), 0u, coeff(cidx), 1u, pctrl, coeff(0u));
            if (!emit(ins, n) || !front_face_bool(input, t)) return false;
            if (pctrl == 2u && !in_control_flow) w_stored = true;
            result = temp(t);
            if (in_control_flow) return true;
            input_loaded[input][vcomp] = true;
            input_temp[input][vcomp] = t;
        }
        result = temp(input_temp[input][vcomp]);
        return true;
    }

    bool load_input_into(uint8_t dst_temp, uint32_t input, uint32_t vcomp) {
        if (input >= 4u || vcomp >= 4u) {
            fail("bad varying input");
            return false;
        }
        out.uses_varying = true;
        uint8_t ins[16];
        const uint16_t cidx = coeff_index(input, vcomp);
        const uint32_t pctrl = persp_ctl(input, vcomp);
        uint32_t n = enc_ditr(ins, temp(dst_temp), 0u, coeff(cidx), 1u, pctrl, coeff(0u));
        if (!emit(ins, n) || !front_face_bool(input, dst_temp)) return false;
        if (pctrl == 2u && !in_control_flow) w_stored = true;
        return true;
    }

    // Front facing comes as 1.0 / 0.0 with the vertices (sw_pipe prims batch): the IR's bool
    bool front_face_bool(uint32_t input, uint8_t t) {
        if (input >= ir.inputs.size() || ir.inputs[input].sem != gpu::shader::Sem::kFrontFace) return true;
        uint8_t ins[40];
        return emit(ins, enc_bcmp(ins, temp(t), temp(t), const_reg(kConstZero), TstOp::kNe, TstType::kF32));
    }

    // Perspective iteration stores 1 / W with the first component and multiplies the others by it (vendor form); until
    // a store outside control flow every load stores. Noperspective and flat inputs: none.
    uint32_t persp_ctl(uint32_t input, uint32_t vcomp) const {
        if (!out.perspective || (out.np_mask >> input & 1u)) return 0u;
        return vcomp == 0u || !w_stored ? 2u : 3u;
    }

    uint32_t swz_lane(const gpu::shader::Src& s, uint32_t comp) const {
        return gpu::shader::swz_comp(s.swizzle, static_cast<uint8_t>(comp));
    }

    bool materialize_imm(uint32_t bits, Reg& result) {
        if (bits == 0u) {
            result = const_reg(kConstZero);
            return true;
        }
        if (bits == 0x3f800000u) {
            result = const_reg(kConstOne);
            return true;
        }
        for (uint32_t i = 0; i < imm_cache_n; ++i) {
            if (imm_cache_bits[i] == bits) {
                result = temp(imm_cache_reg[i]);
                return true;
            }
        }
        const uint8_t t = alloc_temp();
        if (t == 0xffu) return false;
        uint8_t ins[16];
        if (!emit(ins, enc_mov_imm(ins, temp(t), bits))) return false;
        if (!in_control_flow && imm_cache_n < kImmCacheSize) {
            imm_cache_bits[imm_cache_n] = bits;
            imm_cache_reg[imm_cache_n] = t;
            ++imm_cache_n;
        }
        result = temp(t);
        return true;
    }

    // Most USC ALU operands only accept temp registers on BXE; move a
    // constant register operand into a fresh temp when required (reusing
    // cached 0.0 / 1.0 temp slots to keep register pressure low).
    bool to_temp(const Reg& r, Reg& out) {
        if (r.bank == 1u) {
            out = r;
            return true;
        }
        if (r.bank == 0u && r.num == kConstOne && one_tmp != 0xffu) {
            out = temp(one_tmp);
            return true;
        }
        if (r.bank == 0u && r.num == kConstZero && zero_tmp != 0xffu) {
            out = temp(zero_tmp);
            return true;
        }
        const uint8_t t = alloc_temp();
        if (t == 0xffu) return false;
        uint8_t ins[16];
        if (!emit(ins, enc_mov(ins, temp(t), r))) return false;
        if (!in_control_flow && r.bank == 0u && r.num == kConstOne) one_tmp = t;
        else if (!in_control_flow && r.bank == 0u && r.num == kConstZero) zero_tmp = t;
        out = temp(t);
        return true;
    }

    bool const_temp(uint32_t bits, uint8_t& slot) {
        if (slot != 0xffu) return true;
        Reg r{};
        if (!materialize_imm(bits, r)) return false;
        if (!to_temp(r, r)) return false;
        if (r.bank != 1u) {
            fail("constant materialization");
            return false;
        }
        slot = static_cast<uint8_t>(r.num);
        return true;
    }

    bool apply_src_modifiers(Reg raw, bool neg, bool abs, Reg& result) {
        if (!neg && !abs) {
            result = raw;
            return true;
        }
        if (!to_temp(raw, raw)) return false;
        // x * 1 with the modifiers: x * 1 + 0 would turn -0 into +0
        if (!const_temp(0x3f800000u, one_tmp)) return false;
        const uint8_t t = alloc_temp();
        if (t == 0xffu) return false;
        uint8_t ins[16];
        const uint32_t n = enc_mul(ins, temp(t), raw, temp(one_tmp), false, false, neg, abs);
        if (!emit(ins, n)) return false;
        result = temp(t);
        return true;
    }

    bool resolve_src(const gpu::shader::Src& s, uint32_t dst_comp, Reg& result) {
        if (s.rel != gpu::shader::kNoRel || (s.buf != 0u && s.file != gpu::shader::File::kConst)) {
            fail("relative/array source");
            return false;
        }
        if (s.file == gpu::shader::File::kConst) {
            const uint32_t b = s.buf;
            if (!consts || b >= FragConsts::kMaxBufs || !consts->data[b]) {
                fail("unsupported source file");
                return false;
            }
            const uint32_t lane = swz_lane(s, dst_comp);
            const uint64_t off = (uint64_t{s.index} * 4u + lane) * 4u;
            if (off + 4u > consts->bytes[b]) {
                fail("constant buffer out of range");
                return false;
            }
            const uint8_t* p = consts->data[b] + off;
            uint32_t bits = uint32_t{p[0]} | (uint32_t{p[1]} << 8u) |
                            (uint32_t{p[2]} << 16u) | (uint32_t{p[3]} << 24u);
            if (s.abs) bits &= 0x7fffffffu;
            if (s.neg) bits ^= 0x80000000u;
            return materialize_imm(bits, result);
        }
        if (s.file == gpu::shader::File::kImm) {
            if (s.index >= ir.imm.size() / 4u) {
                fail("bad immediate index");
                return false;
            }
            uint32_t lane = swz_lane(s, dst_comp);
            if (lane >= 4u) {
                fail("bad immediate swizzle");
                return false;
            }
            uint32_t bits = ir.imm[s.index * 4u + lane];
            if (s.abs) bits &= 0x7fffffffu;
            if (s.neg) bits ^= 0x80000000u;
            return materialize_imm(bits, result);
        }
        Reg raw{};
        if (s.file == gpu::shader::File::kInput) {
            if (s.index >= ir.inputs.size() || s.index >= 4u) {
                fail("bad shader input");
                return false;
            }
            const uint32_t vcomp = swz_lane(s, dst_comp);
            if (!load_input_component(s.index, vcomp, raw)) return false;
        } else if (s.file == gpu::shader::File::kTemp) {
            if (s.index >= kMaxIrTemps) {
                fail("temp index out of range");
                return false;
            }
            const uint32_t comp = swz_lane(s, dst_comp);
            if (comp >= 4u || temp_map[s.index][comp] == 0xffu) {
                fail("read of undefined temp component");
                return false;
            }
            raw = temp(temp_map[s.index][comp]);
        } else {
            fail("unsupported source file");
            return false;
        }
        return apply_src_modifiers(raw, s.neg, s.abs, result);
    }

    bool load_tex_coords(const gpu::shader::Src& s, uint8_t& base) {
        Reg rx{}, ry{};
        if (!resolve_src(s, 0u, rx) || !resolve_src(s, 1u, ry)) return false;
        const uint8_t cx = alloc_temp_contiguous(2u);
        if (cx == 0xffu) return false;
        const uint8_t cy = static_cast<uint8_t>(cx + 1u);
        uint8_t ins[16];
        if (!(rx.bank == 1u && rx.num == cx)) {
            const uint32_t n = enc_mov(ins, temp(cx), rx);
            if (!emit(ins, n)) return false;
        }
        if (!(ry.bank == 1u && ry.num == cy)) {
            const uint32_t n = enc_mov(ins, temp(cy), ry);
            if (!emit(ins, n)) return false;
        }
        base = cx;
        return true;
    }

    bool load_tex_coords_proj(const gpu::shader::Src& s, uint8_t& base) {
        Reg ru{}, rv{}, rq{};
        if (!resolve_src(s, 0u, ru) || !resolve_src(s, 1u, rv) ||
            !resolve_src(s, 3u, rq))
            return false;
        if (!to_temp(ru, ru) || !to_temp(rv, rv) || !to_temp(rq, rq)) return false;
        const uint8_t rqt = alloc_temp();
        if (rqt == 0xffu) return false;
        uint8_t ins[16];
        uint32_t n = enc_sngl(ins, temp(rqt), rq, SnglOp::kRcp);
        if (!n) {
            fail("single-source register out of range");
            return false;
        }
        if (!emit(ins, n)) return false;
        const uint8_t cx = alloc_temp_contiguous(2u);
        if (cx == 0xffu) return false;
        const uint8_t cy = static_cast<uint8_t>(cx + 1u);
        n = enc_mul(ins, temp(cx), ru, temp(rqt));
        if (!emit(ins, n)) return false;
        n = enc_mul(ins, temp(cy), rv, temp(rqt));
        if (!emit(ins, n)) return false;
        base = cx;
        return true;
    }

    // Texture results res_base..+3 to the destination, saturated if asked
    bool write_tex_result(const gpu::shader::Inst& in, uint8_t res_base) {
        const bool dst_temp = in.dst.file == gpu::shader::File::kTemp;
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(in.dst.mask & (1u << c))) continue;
            uint8_t ins2[16]{};
            if (in.dst.sat) {
                uint32_t n = enc_max(ins2, temp(res_base + c), temp(res_base + c),
                                     const_reg(kConstZero));
                if (!emit(ins2, n)) return false;
                n = enc_min(ins2, temp(res_base + c), temp(res_base + c),
                            const_reg(kConstOne));
                if (!emit(ins2, n)) return false;
            }
            if (dst_temp) {
                uint8_t& slot = temp_map[in.dst.index][c];
                if (slot == 0xffu) {
                    slot = static_cast<uint8_t>(res_base + c);
                } else if (slot != res_base + c) {
                    const uint32_t mn = enc_mov(ins2, temp(slot), temp(res_base + c));
                    if (!emit(ins2, mn)) return false;
                }
            } else {
                const uint32_t oidx = in.dst.index;
                if (oidx >= ir.outputs.size()) {
                    fail("output index out of range");
                    return false;
                }
                uint8_t ins3[16]{};
                const uint32_t mn = enc_mov(ins3, temp(static_cast<uint16_t>(out_tbase[oidx] + c)),
                                            temp(res_base + c));
                if (!emit(ins3, mn)) return false;
                out_written[oidx] |= 1u << c;
            }
        }
        return true;
    }

    const gpu::shader::Sampler* find_sampler(uint32_t unit) const {
        for (const auto& s : ir.samplers)
            if (s.unit == unit) return &s;
        return nullptr;
    }

    // Shared register of a driver data word (TexMeta) of unit
    Reg meta_reg(uint32_t unit, uint32_t word) {
        out.meta_mask |= 1u << unit;
        return shared(static_cast<uint16_t>(tex_meta_reg(out.shared_units, unit) + word));
    }

    bool emit_u(const uint8_t* ins, uint32_t n, const char* why) {
        if (!n) {
            fail(why);
            return false;
        }
        return emit(ins, n);
    }

    // Float of an i32 source component
    bool int_to_float(const gpu::shader::Src& src, uint32_t comp, uint8_t dst) {
        Reg r{};
        uint8_t ins[32];
        if (!resolve_src(src, comp, r) || !to_temp(r, r)) return false;
        return emit_u(ins, enc_unpck(ins, temp(dst), r, PckFmt::kS32, false), "texture operand register");
    }

    // {lo, hi} = layer address: base + stride * clamp(floor(layer + 0.5), 0, layers - 1) (GL 4.6 8.14.2 array layer)
    bool emit_layer_address(uint32_t unit, Reg layer, uint8_t lo) {
        uint8_t ins[32];
        Reg one{}, half{};
        const uint8_t t0 = alloc_temp(), t1 = alloc_temp(), tm = alloc_temp(), idx = alloc_temp();
        if (t0 == 0xffu || t1 == 0xffu || tm == 0xffu || idx == 0xffu) return false;
        if (!to_temp(layer, layer) || !to_temp(const_reg(kConstOne), one)) return false;
        if (!materialize_imm(0x3f000000u, half) || !to_temp(half, half)) return false;
        if (!emit_u(ins, enc_fma(ins, temp(t0), layer, one, half), "array layer register") ||
            !emit_u(ins, enc_max(ins, temp(t1), temp(t0), const_reg(kConstZero)), "array layer register") ||
            !emit_u(ins, enc_mov(ins, temp(tm), meta_reg(unit, kMetaLayerMax)), "array layer register") ||
            !emit_u(ins, enc_min(ins, temp(t0), temp(t1), temp(tm)), "array layer register") ||
            !emit_u(ins, enc_pck(ins, temp(idx), temp(t0), PckFmt::kU32, true, false), "array layer register"))
            return false;
        return emit_u(ins,
                      enc_imadd64(ins, temp(lo), temp(static_cast<uint16_t>(lo + 1u)),
                                  meta_reg(unit, kMetaLayerStride), temp(idx), meta_reg(unit, kMetaBaseLo),
                                  meta_reg(unit, kMetaBaseHi)),
                      "array layer register");
    }

    // textureSize: (base level extent >> lod, at least 1; layers), levels in .w
    bool emit_tex_size(const gpu::shader::Inst& in, gpu::shader::TexTarget tt) {
        using TT = gpu::shader::TexTarget;
        const uint8_t res = alloc_temp_contiguous(4u);
        const uint8_t lod = alloc_temp(), e = alloc_temp(), t = alloc_temp(), m = alloc_temp();
        if (res == 0xffu || lod == 0xffu || e == 0xffu || t == 0xffu || m == 0xffu) return false;
        uint8_t ins[32];
        const bool lods = tt != TT::kRect;
        if (lods) {
            if (!int_to_float(in.src[0], 0u, lod)) return false;
            Reg one{};
            if (!to_temp(const_reg(kConstOne), one)) return false;
            // e = 2^-lod
            if (!emit_u(ins, enc_fma(ins, temp(t), temp(lod), one, const_reg(kConstZero), false, true), "size register") ||
                !emit_u(ins, enc_sngl(ins, temp(e), temp(t), SnglOp::kExp2), "size register"))
                return false;
        }
        const bool arr = tt == TT::k1DArray || tt == TT::k2DArray;
        const uint32_t dims = tt == TT::k1D || tt == TT::k1DArray ? 1u : tt == TT::k3D ? 3u : 2u;
        Reg one{};
        if (!to_temp(const_reg(kConstOne), one)) return false;
        for (uint32_t c = 0; c < 4u; ++c) {
            const uint8_t r = static_cast<uint8_t>(res + c);
            uint32_t word = 0u;
            if (c < dims) word = c == 0u ? kMetaWidth : c == 1u ? kMetaHeight : kMetaLayers;
            else if (c == dims && arr) word = kMetaLayers;
            else if (c == 3u) word = kMetaLevels;
            else {
                if (!emit_u(ins, enc_mov(ins, temp(r), const_reg(kConstZero)), "size register")) return false;
                continue;
            }
            if (!emit_u(ins, enc_mov(ins, temp(m), meta_reg(in.unit, word)), "size register")) return false;
            uint8_t v = m;
            if (c < dims) {
                if (lods && !emit_u(ins, enc_mul(ins, temp(t), temp(m), temp(e)), "size register")) return false;
                if (!emit_u(ins, enc_max(ins, temp(m), temp(lods ? t : m), one), "size register")) return false;
                v = m;
            }
            if (!emit_u(ins, enc_pck(ins, temp(r), temp(v), PckFmt::kU32, true, false), "size register")) return false;
        }
        return write_int_result(in, res);
    }

    // Integer results res..+3 to the destination
    bool write_int_result(const gpu::shader::Inst& in, uint8_t res) {
        if (in.dst.sat) {
            fail("saturated integer texture result");
            return false;
        }
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(in.dst.mask & (1u << c))) continue;
            Reg d{};
            bool to_int = false;
            uint8_t ins[16];
            if (!resolve_dst(in.dst, c, false, d, to_int)) return false;
            if (!emit(ins, enc_mov(ins, d, temp(static_cast<uint16_t>(res + c))))) return false;
            if (!finish_dst(in.dst, c, false, d, to_int)) return false;
        }
        return true;
    }

    // Sampling through the general smp: 1D, 2D, rect, 3D and cube targets and 1D / 2D arrays, whose layer the shader
    // turns into the image address (texture address override, Mesa pco_nir_tex.c:656-690); texelFetch and textureSize
    bool emit_sample(const gpu::shader::Inst& in) {
        using TT = gpu::shader::TexTarget;
        using O = gpu::shader::Op;
        const gpu::shader::Sampler* sm = find_sampler(in.unit);
        if (!sm || in.unit >= kMaxTextureUnits || sm->target != in.target) {
            fail("unsupported texture target or unit");
            return false;
        }
        const TT tt = in.target;
        uint32_t nc = 0u;
        switch (tt) {
        case TT::k1D: case TT::k1DArray: nc = 1u; break;
        case TT::k2D: case TT::k2DArray: case TT::kRect: nc = 2u; break;
        case TT::k3D: case TT::kCube: nc = 3u; break;
        default: fail("unsupported sampler target or return type"); return false;
        }
        const bool offset = in.op != O::kTxs && (in.offset[0] || in.offset[1] || in.offset[2]);
        if (offset && tt == TT::kCube) {
            fail("texture offset on a cube texture");
            return false;
        }
        const bool array = tt == TT::k1DArray || tt == TT::k2DArray;
        out.uses_texture = true;
        out.texture_unit = in.unit;
        out.texture_mask |= 1u << in.unit;
        if (in.op == O::kTxs) return emit_tex_size(in, tt);
        // TXP divides the coordinates but not the layer of arrays, and the direction of cube maps (sw_tex); cube
        // gradients and fetches stay refused (no cube lookup in the model; GLSL has no cube texelFetch)
        if ((in.op == O::kTxd && tt == TT::kCube) || (in.op == O::kTxf && tt == TT::kCube)) {
            fail("unsupported texture op for the target");
            return false;
        }
        const bool fetch = in.op == O::kTxf;
        uint32_t lod_words = 0u;
        if (in.op == O::kTxb || in.op == O::kTxl || (fetch && tt != TT::kRect)) lod_words = 1u;
        else if (in.op == O::kTxd) lod_words = 2u * nc;
        else if (array) lod_words = 1u; // per pixel LOD bias 0 with the address override
        const uint32_t nwords = nc + lod_words + (array ? 2u : 0u) + (offset ? 1u : 0u);
        const uint8_t data = alloc_temp_contiguous(nwords);
        const uint8_t res = alloc_temp_contiguous(4u);
        if (data == 0xffu || res == 0xffu) return false;
        uint8_t ins[32];
        // Coordinates, divided by q for TXP; integer ones of TXF as floats
        Reg rq{};
        uint8_t rcp = 0xffu;
        if (in.op == O::kTxp) {
            rcp = alloc_temp();
            if (rcp == 0xffu || !resolve_src(in.src[0], 3u, rq) || !to_temp(rq, rq) ||
                !emit_u(ins, enc_sngl(ins, temp(rcp), rq, SnglOp::kRcp), "texture operand register"))
                return false;
        }
        for (uint32_t c = 0; c < nc; ++c) {
            const uint8_t d = static_cast<uint8_t>(data + c);
            if (fetch) {
                if (!int_to_float(in.src[0], c, d)) return false;
                continue;
            }
            Reg r{};
            if (!resolve_src(in.src[0], c, r)) return false;
            if (rcp != 0xffu) {
                if (!to_temp(r, r) || !emit_u(ins, enc_mul(ins, temp(d), r, temp(rcp)), "texture operand register"))
                    return false;
            } else if (!(r.bank == 1u && r.num == d) &&
                       !emit_u(ins, enc_mov(ins, temp(d), r), "texture operand register")) {
                return false;
            }
        }
        // LOD words
        const uint8_t lw = static_cast<uint8_t>(data + nc);
        SmpLod lodm = SmpLod::kNormal;
        if (in.op == O::kTxb || in.op == O::kTxl) {
            Reg r{};
            lodm = in.op == O::kTxb ? SmpLod::kBias : SmpLod::kReplace;
            if (!resolve_src(in.src[1], 0u, r) || !emit_u(ins, enc_mov(ins, temp(lw), r), "texture operand register"))
                return false;
        } else if (fetch && tt != TT::kRect) {
            lodm = SmpLod::kReplace;
            if (!int_to_float(in.src[1], 0u, lw)) return false;
        } else if (in.op == O::kTxd) {
            lodm = SmpLod::kGrad;
            for (uint32_t c = 0; c < nc; ++c)
                for (uint32_t k = 0; k < 2u; ++k) {
                    Reg r{};
                    if (!resolve_src(in.src[1u + k], c, r) ||
                        !emit_u(ins, enc_mov(ins, temp(static_cast<uint16_t>(lw + 2u * c + k)), r),
                                "texture operand register"))
                        return false;
                }
        } else if (array) {
            lodm = SmpLod::kBias;
            if (!emit_u(ins, enc_mov(ins, temp(lw), const_reg(kConstZero)), "texture operand register")) return false;
        }
        if (array) {
            Reg layer{};
            if (fetch) {
                const uint8_t lf = alloc_temp();
                if (lf == 0xffu || !int_to_float(in.src[0], nc, lf)) return false;
                layer = temp(lf);
            } else if (!resolve_src(in.src[0], nc, layer)) {
                return false;
            }
            if (!emit_layer_address(in.unit, layer, static_cast<uint8_t>(lw + lod_words))) return false;
        }
        // Lookup word: signed texel offsets u bits 0..5, v 6..11, w 12..15 (Mesa pco_nir_tex.c:303-322,
        // rogue_hw_defs.h:198-205)
        if (offset) {
            const uint32_t look = (static_cast<uint32_t>(in.offset[0]) & 63u) | (static_cast<uint32_t>(in.offset[1]) & 63u) << 6 |
                                  (static_cast<uint32_t>(in.offset[2]) & 15u) << 12;
            if (!emit_u(ins, enc_movi32(ins, temp(static_cast<uint16_t>(data + nwords - 1u)), look), "texture operand register"))
                return false;
        }
        Smp smp;
        smp.dst = temp(res), smp.data = temp(data);
        smp.image = shared(static_cast<uint16_t>(in.unit * kTexStateDwords + 4u));
        smp.sampler = fetch ? meta_reg(in.unit, kMetaFetchSampler) : shared(static_cast<uint16_t>(in.unit * kTexStateDwords));
        smp.dim = nc, smp.lod = lodm;
        smp.pplod = lodm == SmpLod::kBias || lodm == SmpLod::kReplace;
        smp.tao = array;
        smp.soo = offset;
        smp.nncoords = fetch || tt == TT::kRect;
        // integer samplers return the raw values (Mesa pco_nir_tex.c:236)
        smp.fcnorm = sm->ret == gpu::shader::TexRet::kFloat;
        if (!emit_u(ins, enc_smp(ins, smp), "texture temporary register out of range")) return false;
        const uint32_t pad = (8u - ((out.bytes() + 4u) & 7u)) & 7u;
        if (!emit(ins, enc_wdf(ins, 0u, pad))) return false;
        return write_tex_result(in, res);
    }

    bool emit_tex(const gpu::shader::Inst& in) {
        const gpu::shader::Sampler* sm = nullptr;
        for (const auto& s : ir.samplers)
            if (s.unit == in.unit) { sm = &s; break; }
        if (!sm) {
            fail("unsupported texture target or unit");
            return false;
        }
        if (sm->target != gpu::shader::TexTarget::k2D && sm->target != gpu::shader::TexTarget::kRect) {
            fail("unsupported sampler target or return type");
            return false;
        }
        if ((in.target != gpu::shader::TexTarget::k2D &&
             in.target != gpu::shader::TexTarget::kRect) ||
            in.unit >= kMaxTextureUnits) {
            fail("unsupported texture target or unit");
            return false;
        }
        if (in.offset[0] || in.offset[1] || in.offset[2]) {
            fail("texture offset unsupported");
            return false;
        }
        const bool dst_temp = in.dst.file == gpu::shader::File::kTemp;
        const bool dst_out = in.dst.file == gpu::shader::File::kOutput && in.dst.index < ir.outputs.size();
        if ((!dst_temp && !dst_out) || in.dst.mask == 0u ||
            in.dst.rel != gpu::shader::kNoRel ||
            (dst_temp && in.dst.index >= kMaxIrTemps)) {
            fail("unsupported texture destination");
            return false;
        }
        if (in.src[0].file == gpu::shader::File::kNone) {
            fail("missing texture coordinates");
            return false;
        }
        uint8_t coord_base = 0;
        if (in.op == gpu::shader::Op::kTxp) {
            if (!load_tex_coords_proj(in.src[0], coord_base)) return false;
        } else {
            if (!load_tex_coords(in.src[0], coord_base)) return false;
        }
        const uint8_t res_base = alloc_temp_contiguous(4u);
        if (res_base == 0xffu) return false;
        uint8_t ins[32]{};
        const uint32_t shared_base = sm->unit * 8u;
        const bool nncoords = sm->target == gpu::shader::TexTarget::kRect ||
                              in.target == gpu::shader::TexTarget::kRect;
        const uint32_t n = enc_smp2d(ins, temp(res_base), 0u, temp(coord_base),
                                     shared(shared_base + 4u), shared(shared_base),
                                     4u, sm->ret == gpu::shader::TexRet::kFloat, nncoords);
        if (!n) {
            fail("texture temporary register out of range");
            return false;
        }
        if (!emit(ins, n)) return false;
        // Align the next instruction group to 8 bytes, folding pco-style
        // padding into the WDF group length.
        const uint32_t pad = (8u - ((out.bytes() + 4u) & 7u)) & 7u;
        const uint32_t wn = enc_wdf(ins, 0u, pad);
        if (!emit(ins, wn)) return false;
        if (!write_tex_result(in, res_base)) return false;
        out.uses_texture = true;
        out.texture_unit = sm->unit;
        out.texture_mask |= 1u << sm->unit;
        return true;
    }

    bool resolve_dst(const gpu::shader::Dst& d, uint32_t comp, bool sat, Reg& result,
                     bool& to_internal) {
        to_internal = false;
        if (d.rel != gpu::shader::kNoRel) {
            fail("relative destination");
            return false;
        }
        if (d.file == gpu::shader::File::kTemp) {
            if (d.index >= kMaxIrTemps) {
                fail("temp index out of range");
                return false;
            }
            uint8_t& slot = temp_map[d.index][comp];
            if (sat || hazard_) {
                const uint8_t t = alloc_temp();
                if (t == 0xffu) return false;
                if (hazard_) hz_tmp_[comp] = t;
                result = temp(t);
                return true;
            }
            if (slot == 0xffu) {
                const uint8_t t = alloc_temp();
                if (t == 0xffu) return false;
                slot = t;
            }
            result = temp(slot);
            return true;
        }
        if (d.file == gpu::shader::File::kOutput) {
            if (d.index >= ir.outputs.size()) {
                fail("output index out of range");
                return false;
            }
            if (sat) {
                const uint8_t t = alloc_temp();
                if (t == 0xffu) return false;
                result = temp(t);
                to_internal = true;
                return true;
            }
            result = temp(static_cast<uint16_t>(out_tbase[d.index] + comp));
            return true;
        }
        fail("unsupported destination file");
        return false;
    }

    bool finish_dst(const gpu::shader::Dst& d, uint32_t comp, bool sat, Reg result,
                    bool to_internal) {
        if (sat) {
            uint8_t ins[16];
            const Reg c0 = const_reg(kConstZero), c1 = const_reg(kConstOne);
            uint32_t n = enc_max(ins, result, result, c0);
            if (!emit(ins, n)) return false;
            n = enc_min(ins, result, result, c1);
            if (!emit(ins, n)) return false;
            if (to_internal) {
                n = enc_mov(ins, temp(static_cast<uint16_t>(out_tbase[d.index] + comp)), result);
                if (!emit(ins, n)) return false;
            } else if (d.file == gpu::shader::File::kTemp && !hazard_) {
                uint8_t& slot = temp_map[d.index][comp];
                const uint8_t t = static_cast<uint8_t>(slot == 0xffu ? (slot = alloc_temp()) : slot);
                if (t == 0xffu) return false;
                if (slot != result.num || result.bank != 1u) {
                    n = enc_mov(ins, temp(slot), result);
                    if (!emit(ins, n)) return false;
                }
            }
        }
        if (d.file == gpu::shader::File::kOutput && d.index < ir.outputs.size() && (d.mask & (1u << comp)))
            out_written[d.index] |= 1u << comp;
        return true;
    }

    bool emit_mov(const gpu::shader::Dst& d, const gpu::shader::Src& s) {
        // Direct input-to-temp Mov: load the varying straight into the
        // destination temp register (avoids a copy and extra temp per
        // component, matching Mesa's compact code).
        if (!d.sat && d.file == gpu::shader::File::kTemp && s.file == gpu::shader::File::kInput &&
            !s.neg && !s.abs && s.rel == gpu::shader::kNoRel && s.buf == 0u &&
            s.index < ir.inputs.size() && s.index < 4u && d.index < kMaxIrTemps) {
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(d.mask & (1u << c))) continue;
                uint8_t& slot = temp_map[d.index][c];
                if (slot == 0xffu) {
                    const uint8_t t = alloc_temp();
                    if (t == 0xffu) return false;
                    slot = t;
                }
                const uint32_t vcomp = swz_lane(s, c);
                if (!load_input_into(slot, s.index, vcomp)) return false;
            }
            return true;
        }
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(d.mask & (1u << c))) continue;
            Reg src{}, dst{};
            bool to_internal = false;
            if (!resolve_src(s, c, src)) return false;
            if (!resolve_dst(d, c, d.sat, dst, to_internal)) return false;
            uint8_t ins[16];
            const uint32_t n = enc_mov(ins, dst, src);
            if (!emit(ins, n)) return false;
            if (!finish_dst(d, c, d.sat, dst, to_internal)) return false;
        }
        return true;
    }

    bool emit_unary_binary(gpu::shader::Op op, const gpu::shader::Dst& d,
                           const gpu::shader::Src& s0, const gpu::shader::Src& s1) {
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(d.mask & (1u << c))) continue;
            Reg a{}, b{}, dst{};
            bool to_internal = false;
            if (!resolve_src(s0, c, a)) return false;
            if (!to_temp(a, a)) return false;
            if (!resolve_src(s1, c, b)) return false;
            if (op == gpu::shader::Op::kMul || op == gpu::shader::Op::kDiv ||
                op == gpu::shader::Op::kPow) {
                if (!to_temp(b, b)) return false;
            }
            if (!resolve_dst(d, c, d.sat, dst, to_internal)) return false;
            uint8_t ins[16];
            uint32_t n = 0;
            switch (op) {
            case gpu::shader::Op::kMax: n = enc_max(ins, dst, a, b); break;
            case gpu::shader::Op::kMin: n = enc_min(ins, dst, a, b); break;
            case gpu::shader::Op::kMul: n = enc_mul(ins, dst, a, b); break;
            case gpu::shader::Op::kDiv: {
                const uint8_t r = alloc_temp();
                if (r == 0xffu) return false;
                n = enc_sngl(ins, temp(r), b, SnglOp::kRcp);
                if (!n) { fail("single-source register out of range"); return false; }
                if (!emit(ins, n)) return false;
                n = enc_mul(ins, dst, a, temp(r));
                break;
            }
            case gpu::shader::Op::kPow: {
                const uint8_t l = alloc_temp();
                if (l == 0xffu) return false;
                n = enc_sngl(ins, temp(l), a, SnglOp::kLog2);
                if (!n) { fail("single-source register out of range"); return false; }
                if (!emit(ins, n)) return false;
                const uint8_t m = alloc_temp();
                if (m == 0xffu) return false;
                n = enc_mul(ins, temp(m), temp(l), b);
                if (!emit(ins, n)) return false;
                n = enc_sngl(ins, dst, temp(m), SnglOp::kExp2);
                if (!n) { fail("single-source register out of range"); return false; }
                break;
            }
            default: fail("unsupported op"); return false;
            }
            if (!emit(ins, n)) return false;
            if (!finish_dst(d, c, d.sat, dst, to_internal)) return false;
        }
        return true;
    }

    bool emit_sngl_unary(gpu::shader::Op op, const gpu::shader::Dst& d,
                         const gpu::shader::Src& s) {
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(d.mask & (1u << c))) continue;
            Reg a{}, dst{};
            bool to_internal = false;
            if (!resolve_src(s, c, a)) return false;
            if (!to_temp(a, a)) return false;
            if (!resolve_dst(d, c, d.sat, dst, to_internal)) return false;
            uint8_t ins[16];
            uint32_t n = 0;
            if (op == gpu::shader::Op::kFloor || op == gpu::shader::Op::kFract) {
                if (!const_temp(0x3f800000u, one_tmp)) return false;
                const uint8_t fl = alloc_temp();
                if (fl == 0xffu) return false;
                n = enc_mul(ins, temp(fl), a, temp(one_tmp), false, true);
                if (!emit(ins, n)) return false;
                if (op == gpu::shader::Op::kFloor) {
                    n = enc_mov(ins, dst, temp(fl));
                } else {
                    n = enc_fma(ins, dst, temp(fl), temp(one_tmp), a, false, true, false);
                }
            } else if (op == gpu::shader::Op::kSqrt) {
                const uint8_t t = alloc_temp();
                if (t == 0xffu) return false;
                n = enc_sngl(ins, temp(t), a, SnglOp::kRsq);
                if (!n) { fail("single-source register out of range"); return false; }
                if (!emit(ins, n)) return false;
                n = enc_sngl(ins, dst, temp(t), SnglOp::kRcp);
                if (!n) { fail("single-source register out of range"); return false; }
            } else {
                SnglOp so = SnglOp::kRcp;
                switch (op) {
                case gpu::shader::Op::kRcp: so = SnglOp::kRcp; break;
                case gpu::shader::Op::kRsq: so = SnglOp::kRsq; break;
                case gpu::shader::Op::kLog2: so = SnglOp::kLog2; break;
                case gpu::shader::Op::kExp2: so = SnglOp::kExp2; break;
                default: fail("unsupported unary op"); return false;
                }
                n = enc_sngl(ins, dst, a, so);
                if (!n) { fail("single-source register out of range"); return false; }
            }
            if (!emit(ins, n)) return false;
            if (!finish_dst(d, c, d.sat, dst, to_internal)) return false;
        }
        return true;
    }

    bool emit_dot(gpu::shader::Op op, const gpu::shader::Dst& d,
                  const gpu::shader::Src& s0, const gpu::shader::Src& s1) {
        if (!d.mask) return true;
        const uint32_t nc = op == gpu::shader::Op::kDp2 ? 2u
                          : op == gpu::shader::Op::kDp3 ? 3u : 4u;
        Reg acc{};
        for (uint32_t k = 0; k < nc; ++k) {
            Reg a{}, b{};
            if (!resolve_src(s0, k, a) || !resolve_src(s1, k, b)) return false;
            if (!to_temp(a, a) || !to_temp(b, b)) return false;
            const uint8_t t = alloc_temp();
            if (t == 0xffu) return false;
            uint8_t ins[16];
            const uint32_t n = k == 0u ? enc_mul(ins, temp(t), a, b)
                                       : enc_fma(ins, temp(t), a, b, acc);
            if (!emit(ins, n)) return false;
            acc = temp(t);
        }
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(d.mask & (1u << c))) continue;
            Reg dst{};
            bool to_internal = false;
            if (!resolve_dst(d, c, d.sat, dst, to_internal)) return false;
            uint8_t ins[16];
            const uint32_t n = enc_mov(ins, dst, acc);
            if (!emit(ins, n)) return false;
            if (!finish_dst(d, c, d.sat, dst, to_internal)) return false;
        }
        return true;
    }

    bool emit_ternary(gpu::shader::Op op, const gpu::shader::Dst& d,
                      const gpu::shader::Src& s0, const gpu::shader::Src& s1,
                      const gpu::shader::Src& s2) {
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(d.mask & (1u << c))) continue;
            Reg a{}, b{}, cc{}, dst{};
            bool to_internal = false;
            if (!resolve_src(s0, c, a) || !resolve_src(s1, c, b)) return false;
            if (op == gpu::shader::Op::kMad && !resolve_src(s2, c, cc)) return false;
            if (!to_temp(a, a) || !to_temp(b, b)) return false;
            if (op == gpu::shader::Op::kMad && !to_temp(cc, cc)) return false;
            if (!resolve_dst(d, c, d.sat, dst, to_internal)) return false;
            uint8_t ins[16];
            uint32_t n = 0;
            if (op == gpu::shader::Op::kAdd) {
                // Add is lowered to FMA(a, 1.0, b).
                Reg one{};
                if (!to_temp(const_reg(kConstOne), one)) return false;
                n = enc_fma(ins, dst, a, one, b);
                if (!emit(ins, n)) return false;
                if (!finish_dst(d, c, d.sat, dst, to_internal)) return false;
            } else if (op == gpu::shader::Op::kMad) {
                n = enc_fma(ins, dst, a, b, cc);
                if (!emit(ins, n)) return false;
                if (!finish_dst(d, c, d.sat, dst, to_internal)) return false;
            } else {
                fail("unsupported ternary op");
                return false;
            }
        }
        return true;
    }

    bool emit_u32(uint8_t* ins, uint32_t n) { return n && emit(ins, n); }

    bool blend_const_temp(float value, uint8_t& out_t) {
        uint32_t bits = 0;
        __builtin_memcpy(&bits, &value, 4u);
        for (uint32_t i = 0; i < blend_const_n; ++i)
            if (blend_const_bits[i] == bits) {
                out_t = blend_const_tmp[i];
                return true;
            }
        if (blend_const_n >= kBlendConstCache) {
            fail("too many blend constants");
            return false;
        }
        Reg r{};
        if (!materialize_imm(bits, r) || !to_temp(r, r) || r.bank != 1u) {
            fail("blend constant");
            return false;
        }
        blend_const_bits[blend_const_n] = bits;
        blend_const_tmp[blend_const_n] = static_cast<uint8_t>(r.num);
        ++blend_const_n;
        out_t = static_cast<uint8_t>(r.num);
        return true;
    }

    bool blend_one_minus(uint8_t src_t, uint8_t one_t, uint8_t& out_t) {
        const uint8_t t = alloc_temp();
        if (t == 0xffu) return false;
        uint8_t ins[16];
        const uint32_t n = enc_fma(ins, temp(t), temp(src_t), temp(one_t), temp(one_t),
                                   false, true, false);
        if (!emit(ins, n)) return false;
        out_t = t;
        return true;
    }

    bool blend_factor(uint32_t factor, uint32_t c, uint8_t src_base, uint8_t dst_base,
                      uint8_t one_t, uint8_t& out_t) {
        const uint8_t src_c = static_cast<uint8_t>(src_base + c), src_a = static_cast<uint8_t>(src_base + 3u);
        const uint8_t dst_c = static_cast<uint8_t>(dst_base + c);
        const uint8_t s1_c = static_cast<uint8_t>(4u * num_targets + c), s1_a = static_cast<uint8_t>(4u * num_targets + 3u);
        switch (factor) {
        case 0: out_t = zero_tmp; return true;                   // Zero
        case 1: out_t = one_t; return true;                      // One
        case 2: out_t = src_c; return true;                      // SrcColor
        case 3: return blend_one_minus(src_c, one_t, out_t);     // OneMinusSrcColor
        case 4: out_t = dst_c; return true;                      // DstColor
        case 5: return blend_one_minus(dst_c, one_t, out_t);     // OneMinusDstColor
        case 6: out_t = src_a; return true;                      // SrcAlpha
        case 7: return blend_one_minus(src_a, one_t, out_t);     // OneMinusSrcAlpha
        case 8: out_t = static_cast<uint8_t>(dst_base + 3u); return true; // DstAlpha
        case 9: return blend_one_minus(static_cast<uint8_t>(dst_base + 3u), one_t, out_t);
        case 10: return blend_const_temp(blend.color[c], out_t); // ConstColor
        case 11: {
            uint8_t v = 0;
            if (!blend_const_temp(blend.color[c], v)) return false;
            return blend_one_minus(v, one_t, out_t);
        }
        case 12: return blend_const_temp(blend.color[3], out_t); // ConstAlpha
        case 13: {
            uint8_t v = 0;
            if (!blend_const_temp(blend.color[3], v)) return false;
            return blend_one_minus(v, one_t, out_t);
        }
        case 14: { // SrcAlphaSaturate
            if (c == 3u) { out_t = one_t; return true; }
            uint8_t inv_da = 0, v = 0;
            if (!blend_one_minus(static_cast<uint8_t>(dst_base + 3u), one_t, inv_da))
                return false;
            v = alloc_temp();
            if (v == 0xffu) return false;
            uint8_t ins[16];
            const uint32_t n = enc_min(ins, temp(v), temp(src_a), temp(inv_da));
            if (!emit(ins, n)) return false;
            out_t = v;
            return true;
        }
        case 15: out_t = s1_c; return true;                          // Src1Color (one target: temps 4..7)
        case 16: return blend_one_minus(s1_c, one_t, out_t);         // OneMinusSrc1Color
        case 17: out_t = s1_a; return true;                          // Src1Alpha
        case 18: return blend_one_minus(s1_a, one_t, out_t);         // OneMinusSrc1Alpha
        default:
            fail("unsupported blend factor");
            return false;
        }
    }

    // Logic op of the packed colour s_t with packed target t (unpacked and packed again: exact for UNORM8) and the
    // colour mask by bytes, component c in byte c
    bool emit_logic(uint8_t s, uint32_t target, uint32_t r = 0) {
        const uint32_t base = (next_temp + 3u) & ~3u;
        if (base > 63u || base + 6u >= kMaxTempRegs) {
            fail("logic op temp range");
            return false;
        }
        next_temp = base;
        if (bump_temps(6u) == 0xffu) return false;
        const uint8_t d = static_cast<uint8_t>(base + 4u), x = static_cast<uint8_t>(base + 5u);
        uint8_t b[16];
        const bool ints = blend.out.fmt == OutFmt::kInt;
        if (ints ? !emit(b, with_olchk(b, enc_mbyp(b, temp(d), pixout(static_cast<uint16_t>(out_reg[target] + r)))))
                 : (!emit(b, with_olchk(b, enc_unpck_u8888(b, temp(static_cast<uint16_t>(base)), pixout(out_reg[target])))) ||
                    !emit(b, enc_pack_u8888(b, temp(d), temp(static_cast<uint16_t>(base))))))
            return false;
        auto op = [&](uint8_t r, uint8_t p, uint8_t q, LogicOp o) { return emit(b, enc_logical(b, temp(r), temp(p), temp(q), o)); };
        bool ok = true;
        switch (static_cast<abi::PipeLogicOp>(blend.logic_op)) {
        case abi::PipeLogicOp::kClear: ok = op(s, s, s, LogicOp::kXor); break;
        case abi::PipeLogicOp::kAnd: ok = op(s, s, d, LogicOp::kAnd); break;
        case abi::PipeLogicOp::kAndReverse: ok = op(x, s, s, LogicOp::kNor) && op(s, x, d, LogicOp::kNor); break;
        case abi::PipeLogicOp::kCopy: break;
        case abi::PipeLogicOp::kAndInverted: ok = op(x, d, d, LogicOp::kNor) && op(s, s, x, LogicOp::kNor); break;
        case abi::PipeLogicOp::kNoop: ok = op(s, d, d, LogicOp::kOr); break;
        case abi::PipeLogicOp::kXor: ok = op(s, s, d, LogicOp::kXor); break;
        case abi::PipeLogicOp::kOr: ok = op(s, s, d, LogicOp::kOr); break;
        case abi::PipeLogicOp::kNor: ok = op(s, s, d, LogicOp::kNor); break;
        case abi::PipeLogicOp::kEquiv: ok = op(s, s, d, LogicOp::kXnor); break;
        case abi::PipeLogicOp::kInvert: ok = op(s, d, d, LogicOp::kNor); break;
        case abi::PipeLogicOp::kOrReverse: ok = op(x, s, s, LogicOp::kNor) && op(s, x, d, LogicOp::kNand); break;
        case abi::PipeLogicOp::kCopyInverted: ok = op(s, s, s, LogicOp::kNor); break;
        case abi::PipeLogicOp::kOrInverted: ok = op(x, d, d, LogicOp::kNor) && op(s, s, x, LogicOp::kNand); break;
        case abi::PipeLogicOp::kNand: ok = op(s, s, d, LogicOp::kNand); break;
        case abi::PipeLogicOp::kSet: ok = op(s, s, s, LogicOp::kXnor); break;
        default: fail("logic op"); return false;
        }
        if (!ok) return false;
        if ((blend.color_mask & 0xfu) == 0xfu) return true;
        // the bits of the channels the colour mask writes, 8 per channel or the integer fields of register r
        uint32_t m = 0;
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!(blend.color_mask >> c & 1u)) continue;
            uint32_t fr = 0, off = 8u * c, bits = 8u;
            if (ints && c >= blend.out.chans) continue;
            if (ints) int_field(blend.out, c, fr, off, bits);
            if (fr == r) m |= (bits == 32u ? ~0u : (1u << bits) - 1u) << off;
        }
        uint8_t mt = 0xffu, nt = 0xffu;
        return const_temp(m, mt) && const_temp(~m, nt) && op(s, s, mt, LogicOp::kAnd) && op(x, d, nt, LogicOp::kAnd) &&
               op(s, s, x, LogicOp::kOr);
    }

    // Integer field c of an output: register, bit offset and width (memory order, pco_nir_pvfio.c:177-191)
    static void int_field(const FragOut& o, uint32_t c, uint32_t& reg, uint32_t& off, uint32_t& bits) {
        bits = o.bits == 10u && c == 3u ? 2u : o.bits;
        const uint32_t at = o.bits * c;
        reg = at / 32u, off = at % 32u;
    }

    // The target's colour from its output registers into the four temps at base; channels the format lacks read
    // as 0, alpha as 1; integer fields shifted down with the bits above them, which the pack drops
    bool emit_dst_unpack(const FragOut& o, uint16_t reg, uint32_t base) {
        uint8_t ins[16];
        const uint16_t b = static_cast<uint16_t>(base);
        uint32_t have = 4u;
        if (o.fmt == OutFmt::kInt) {
            for (uint32_t c = 0; c < o.chans; ++c) {
                uint32_t r = 0, off = 0, bits = 0;
                int_field(o, c, r, off, bits);
                const Reg d = temp(static_cast<uint16_t>(b + c));
                uint8_t sh = 0xffu;
                if (!emit_u(ins, with_olchk(ins, enc_mbyp(ins, d, pixout(static_cast<uint16_t>(reg + r)))), "blend unpack") ||
                    (off && (!const_temp(off, sh) || !emit_u(ins, enc_shift(ins, d, d, temp(sh), ShiftOp::kShr), "blend unpack"))))
                    return false;
            }
            have = o.chans;
        } else if (o.fmt == OutFmt::kU8) {
            const uint32_t n0 = with_olchk(ins, enc_unpck_u8888(ins, temp(b), pixout(reg)));
            if (!n0 || !emit(ins, n0)) return fail("blend unpack"), false;
        } else if (o.fmt == OutFmt::kF16) {
            for (uint32_t k = 0; 2u * k < o.chans; ++k) {
                const uint32_t rpt = o.chans - 2u * k >= 2u ? 2u : 1u;
                if (!emit_u(ins, with_olchk(ins, enc_unpck(ins, temp(static_cast<uint16_t>(b + 2u * k)), pixout(static_cast<uint16_t>(reg + k)), PckFmt::kF16F16, false, rpt)), "blend unpack"))
                    return false;
            }
            have = o.chans;
        } else {
            if (!emit_u(ins, with_olchk(ins, enc_mbyp(ins, temp(b), pixout(reg))), "blend unpack")) return false;
            have = 1u;
        }
        for (uint32_t c = have; c < 4u; ++c)
            if (!emit_u(ins, enc_mbyp(ins, temp(static_cast<uint16_t>(b + c)), const_reg(c == 3u ? kConstOne : kConstZero)), "blend unpack"))
                return false;
        return true;
    }

    // Blending and colour mask of target t: the program's colour in temps 4 t.., the target in its output registers
    // Integer fields of the colour at temps src into the output registers of target t: masked, shifted and or-ed per
    // register (bitfield insert, pco_nir_pvfio.c:177-191), 32-bit fields as they are; the logic op on the packed words
    bool emit_int_pack(const FragOut& o, uint16_t src, uint32_t t, uint8_t acc) {
        uint8_t ins[16];
        const uint8_t f = alloc_temp();
        if (f == 0xffu) return false;
        for (uint32_t r = 0; r < int_out_regs(o); ++r) {
            bool first = true;
            for (uint32_t c = 0; c < o.chans; ++c) {
                uint32_t fr = 0, off = 0, bits = 0;
                int_field(o, c, fr, off, bits);
                if (fr != r) continue;
                const Reg v = temp(static_cast<uint16_t>(src + c));
                uint8_t mk = 0xffu, sh = 0xffu;
                if (bits == 32u) {
                    if (!emit(ins, enc_mov(ins, temp(acc), v))) return false;
                } else {
                    if (!const_temp((1u << bits) - 1u, mk) || !emit_u(ins, enc_logical(ins, temp(f), v, temp(mk), LogicOp::kAnd), "output pack"))
                        return false;
                    if (off && (!const_temp(off, sh) || !emit_u(ins, enc_shift(ins, temp(f), temp(f), temp(sh), ShiftOp::kLsl), "output pack")))
                        return false;
                    if (!emit_u(ins, first ? enc_mov(ins, temp(acc), temp(f)) : enc_logical(ins, temp(acc), temp(acc), temp(f), LogicOp::kOr),
                                "output pack"))
                        return false;
                }
                first = false;
            }
            if (blend.logic && !emit_logic(acc, t, r)) return fail("logic op"), false;
            if (!emit(ins, enc_mov(ins, pixout(static_cast<uint16_t>(out_reg[t] + r)), temp(acc), true))) return false;
        }
        return true;
    }

    bool emit_blend(uint32_t t) {
        blend = blends[t];
        if (!blend.active() || blend.logic) return true;
        const uint32_t src = 4u * t;
        // Keep the four destination registers as a 4-aligned temp group.
        const uint32_t base = (next_temp + 3u) & ~3u;
        if (base > 63u || base + 4u >= kMaxTempRegs) {
            fail("blend temp range");
            return false;
        }
        // the group past every temp in use: freed temps below it must not take its place
        next_temp = base;
        if (bump_temps(4u) == 0xffu) return false;
        if (!emit_dst_unpack(blend.out, out_reg[t], base)) return false;
        uint8_t one_t = 0xffu, zero_t = 0xffu;
        if (!const_temp(0x3f800000u, one_t) || !const_temp(0u, zero_t)) return false;
        zero_tmp = zero_t;
        // fixed point targets blend the colours clamped to [0, 1], the second colour too (GL 4.6 section 17.3.6.1)
        const uint32_t nclamp = blend.dual_source() ? 8u : 4u;
        for (uint32_t c = 0; blend.enable && blend.out.norm && c < nclamp; ++c) {
            uint8_t ins[16];
            const Reg r = temp(static_cast<uint16_t>(src + c));
            if (!emit(ins, enc_mul(ins, r, r, temp(one_t), true))) return false;
        }
        const uint32_t src_rgb = blend.src_rgb, dst_rgb = blend.dst_rgb, eq_rgb = blend.eq_rgb;
        const uint32_t src_a = blend.src_a, dst_a = blend.dst_a, eq_a = blend.eq_a;
        for (uint32_t c = 0; c < 4u; ++c) {
            const uint32_t mask_bit = 1u << c;
            if (!(blend.color_mask & mask_bit)) {
                uint8_t ins[16];
                const uint32_t n = enc_mov(ins, temp(static_cast<uint16_t>(src + c)),
                                           temp(static_cast<uint16_t>(base + c)));
                if (!emit(ins, n)) return false;
                continue;
            }
            if (!blend.enable) {
                // Color mask only: keep the original source component in r[c].
                continue;
            }
            const uint32_t sf_factor = c == 3u ? src_a : src_rgb;
            const uint32_t df_factor = c == 3u ? dst_a : dst_rgb;
            const uint32_t eq = c == 3u ? eq_a : eq_rgb;
            uint8_t ins[16];
            uint8_t result = 0;
            if (eq == 3u || eq == 4u) { // Min / Max
                result = alloc_temp();
                if (result == 0xffu) return false;
                const uint32_t n = eq == 3u
                    ? enc_min(ins, temp(result), temp(static_cast<uint16_t>(src + c)),
                              temp(static_cast<uint16_t>(base + c)))
                    : enc_max(ins, temp(result), temp(static_cast<uint16_t>(src + c)),
                              temp(static_cast<uint16_t>(base + c)));
                if (!emit(ins, n)) return false;
            } else {
                uint8_t sf = 0, df = 0;
                if (!blend_factor(sf_factor, c, static_cast<uint8_t>(src), static_cast<uint8_t>(base), one_t, sf) ||
                    !blend_factor(df_factor, c, static_cast<uint8_t>(src), static_cast<uint8_t>(base), one_t, df))
                    return false;
                if (eq == 0u) { // Add: dst*df + src*sf
                    const uint8_t ps = alloc_temp();
                    if (ps == 0xffu) return false;
                    uint32_t n = enc_mul(ins, temp(ps), temp(static_cast<uint16_t>(src + c)), temp(sf));
                    if (!emit(ins, n)) return false;
                    result = alloc_temp();
                    if (result == 0xffu) return false;
                    n = enc_fma(ins, temp(result), temp(static_cast<uint16_t>(base + c)),
                                temp(df), temp(ps));
                    if (!emit(ins, n)) return false;
                } else if (eq == 1u || eq == 2u) { // Subtract / ReverseSubtract
                    // Add: src*sf + dst*df; Subtract: src*sf - dst*df;
                    // ReverseSubtract: dst*df - src*sf.
                    const bool rev = eq == 2u;
                    const uint32_t a = rev ? static_cast<uint32_t>(base + c) : src + c;
                    const uint32_t af = rev ? df : sf;
                    const uint32_t b = rev ? src + c : static_cast<uint32_t>(base + c);
                    const uint32_t bf = rev ? sf : df;
                    const uint8_t neg = alloc_temp();
                    if (neg == 0xffu) return false;
                    uint32_t n = enc_fma(ins, temp(neg), temp(static_cast<uint16_t>(b)),
                                         temp(bf), temp(zero_t), false, true, false);
                    if (!emit(ins, n)) return false;
                    result = alloc_temp();
                    if (result == 0xffu) return false;
                    n = enc_fma(ins, temp(result), temp(static_cast<uint16_t>(a)),
                                temp(af), temp(neg));
                    if (!emit(ins, n)) return false;
                } else {
                    fail("unsupported blend equation");
                    return false;
                }
            }
            const uint32_t nm = enc_mov(ins, temp(static_cast<uint16_t>(src + c)), temp(result));
            if (!emit(ins, nm)) return false;
        }
        return true;
    }

    bool run() {
        if (ir.stage != gpu::shader::Stage::kFragment) {
            fail("not a fragment shader");
            return false;
        }
        if (ir.outputs.empty() || ir.outputs.size() > kMaxOutputs) {
            fail("unsupported fragment output count");
            return false;
        }
        out.shared_units = 0u;
        for (const auto& sm : ir.samplers)
            if (sm.unit < kMaxTextureUnits && sm.unit + 1u > out.shared_units) out.shared_units = sm.unit + 1u;
        // targets by the semantic index, whatever the order of the declarations
        num_targets = 0;
        for (uint32_t s = 0; s < ir.outputs.size(); ++s) {
            const auto& o = ir.outputs[s];
            const bool color = o.sem == gpu::shader::Sem::kColor && o.index < kMaxColorTargets && target_slot[o.index] < 0;
            const bool color1 = o.sem == gpu::shader::Sem::kColor1 && o.index == 0u && src1_slot < 0;
            if ((!color && !color1) || o.mask != 0xfu) {
                fail("fragment output must be kColor0..3 or kColor1 vec4");
                return false;
            }
            if (color1) {
                src1_slot = static_cast<int32_t>(s);
                continue;
            }
            target_slot[o.index] = static_cast<int8_t>(s);
            if (o.index + 1u > num_targets) num_targets = o.index + 1u;
        }
        if (!num_targets) {
            fail("fragment output must be kColor0..3 or kColor1 vec4");
            return false;
        }
        for (uint32_t t = 0; t < num_targets; ++t)
            if (target_slot[t] >= 0) out_tbase[target_slot[t]] = static_cast<uint8_t>(4u * t);
        if (src1_slot >= 0) out_tbase[src1_slot] = static_cast<uint8_t>(4u * num_targets);
        out.num_targets = num_targets;
        FragOut outs[kMaxColorTargets];
        for (uint32_t t = 0; t < num_targets; ++t) outs[t] = blends[t].out;
        if (!out_regs(outs, num_targets, out_reg)) {
            fail("colour targets beyond the output registers");
            return false;
        }
        next_temp = 4u * num_targets + (src1_slot >= 0 ? 4u : 0u);
        if (ir.inputs.size() > 4u) {
            fail("unsupported number of fragment inputs");
            return false;
        }
        out.input_count = static_cast<uint32_t>(ir.inputs.size());
        if (!ir.arrays.empty() || !ir.sbufs.empty() || !ir.images.empty()) {
            fail("fragment storage buffers, images or arrays");
            return false;
        }
        if (ir.samplers.size() > kMaxTextureUnits) {
            fail("multiple samplers");
            return false;
        }
        for (const gpu::shader::Sampler& sm : ir.samplers) {
            if ((sm.target != gpu::shader::TexTarget::k1D &&
                 sm.target != gpu::shader::TexTarget::k2D &&
                 sm.target != gpu::shader::TexTarget::kRect &&
                 sm.target != gpu::shader::TexTarget::k3D &&
                 sm.target != gpu::shader::TexTarget::kCube &&
                 sm.target != gpu::shader::TexTarget::k1DArray &&
                 sm.target != gpu::shader::TexTarget::k2DArray) ||
                static_cast<uint32_t>(sm.ret) > static_cast<uint32_t>(gpu::shader::TexRet::kUint)) {
                fail("unsupported sampler target or return type");
                return false;
            }
            if (sm.unit >= kMaxTextureUnits) {
                fail("fragment sampler unit");
                return false;
            }
            out.texture_unit = sm.unit;
        }
        if (ir.temps > kMaxIrTemps) {
            fail("too many IR temps");
            return false;
        }
        out.input_index = 0u;
        Sink sink{out.code, FragProgram::kMaxBytes};
        Flow flow;
        auto flow_ok = [&](bool ok) {
            if (!ok) fail(sink.why ? sink.why : "control flow");
            return ok;
        };
        if (has_flow(ir)) {
            const uint8_t e = alloc_temp();
            if (e == 0xffu || !flow_ok(flow.begin(sink, temp(e))) || !const_temp(0x3f800000u, one_tmp)) return false;
        }
        // F2I / F2U round to zero (pck), I2F / U2F unpack (Mesa pco_trans_nir.c:3711-3734)
        auto emit_conv = [&](PckFmt fmt, bool to_float, const gpu::shader::Inst& ins) -> bool {
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, dreg{};
                bool to_int = false;
                if (!resolve_src(int_src(ins, 0), c, s0) || !to_temp(s0, s0)) return false;
                if (!resolve_dst(ins.dst, c, ins.dst.sat && to_float, dreg, to_int)) return false;
                uint8_t buf[32];
                const uint32_t n = to_float ? enc_unpck(buf, dreg, s0, fmt, false) : enc_pck(buf, dreg, s0, fmt, true, false);
                if (!emit_u(buf, n, "conversion register")) return false;
                if (!finish_dst(ins.dst, c, ins.dst.sat && to_float, dreg, to_int)) return false;
            }
            return true;
        };
        for (const gpu::shader::Inst& i : ir.code)
            if (i.op == gpu::shader::Op::kKill) {
                kill_t = alloc_temp();
                uint8_t b[16];
                if (kill_t == 0xffu || !emit(b, enc_mov(b, temp(kill_t), const_reg(0)))) return false;
                break;
            }

        pool_base = next_temp;
        for (uint32_t pc = 0; pc < ir.code.size(); ++pc) {
            const auto& ins = ir.code[pc];
            if (failed) break;
            hazard_ = dst_hazard(ins);
            for (uint8_t& t : hz_tmp_) t = 0xffu;
            switch (ins.op) {
            case gpu::shader::Op::kNop:
                continue;
            case gpu::shader::Op::kRet:
                if (flow.open() || !trailing_ret(ir, pc)) {
                    fail("return inside control flow");
                    return false;
                }
                continue;
            case gpu::shader::Op::kMov:
                if (!emit_mov(ins.dst, ins.src[0])) return false;
                break;
            case gpu::shader::Op::kMax:
            case gpu::shader::Op::kMin:
            case gpu::shader::Op::kMul:
                if (!emit_unary_binary(ins.op, ins.dst, ins.src[0], ins.src[1])) return false;
                break;
            case gpu::shader::Op::kMad:
            case gpu::shader::Op::kAdd:
                if (!emit_ternary(ins.op, ins.dst, ins.src[0], ins.src[1], ins.src[2])) return false;
                break;
            case gpu::shader::Op::kDp2:
            case gpu::shader::Op::kDp3:
            case gpu::shader::Op::kDp4:
                if (!emit_dot(ins.op, ins.dst, ins.src[0], ins.src[1])) return false;
                break;
            case gpu::shader::Op::kTex:
            case gpu::shader::Op::kTxp:
                if ((ins.target == gpu::shader::TexTarget::k2D || ins.target == gpu::shader::TexTarget::kRect) &&
                    !ins.offset[0] && !ins.offset[1] && !ins.offset[2]) {
                    if (!emit_tex(ins)) return false;
                } else if (!emit_sample(ins)) {
                    return false;
                }
                break;
            case gpu::shader::Op::kTxb:
            case gpu::shader::Op::kTxl:
            case gpu::shader::Op::kTxd:
            case gpu::shader::Op::kTxf:
            case gpu::shader::Op::kTxs:
                if (!emit_sample(ins)) return false;
                break;
            case gpu::shader::Op::kF2I:  if (!emit_conv(PckFmt::kS32, false, ins)) return false; break;
            case gpu::shader::Op::kF2U:  if (!emit_conv(PckFmt::kU32, false, ins)) return false; break;
            case gpu::shader::Op::kI2F:  if (!emit_conv(PckFmt::kS32, true, ins)) return false; break;
            case gpu::shader::Op::kU2F:  if (!emit_conv(PckFmt::kU32, true, ins)) return false; break;
            case gpu::shader::Op::kIf: {
                out.uses_control_flow = true;
                Reg cond{};
                if (!resolve_src(ins.src[0], 0u, cond) || !to_temp(cond, cond) || !flow_ok(flow.if_(sink, cond))) return false;
                in_control_flow = true;
                break;
            }
            case gpu::shader::Op::kElse:
                if (!flow_ok(flow.else_(sink))) return false;
                break;
            case gpu::shader::Op::kEndIf:
                if (!flow_ok(flow.endif(sink))) return false;
                in_control_flow = flow.open();
                break;
            case gpu::shader::Op::kLoop:
                out.uses_control_flow = true;
                if (!flow_ok(flow.loop(sink))) return false;
                in_control_flow = true;
                break;
            case gpu::shader::Op::kBreak:
            case gpu::shader::Op::kCont:
                if (!flow_ok(flow.brk(sink, ins.op == gpu::shader::Op::kCont))) return false;
                break;
            case gpu::shader::Op::kEndLoop:
                if (!flow_ok(flow.endloop(sink))) return false;
                in_control_flow = flow.open();
                break;
            case gpu::shader::Op::kDiv:
            case gpu::shader::Op::kPow:
                if (!emit_unary_binary(ins.op, ins.dst, ins.src[0], ins.src[1])) return false;
                break;
            case gpu::shader::Op::kRcp:
            case gpu::shader::Op::kRsq:
            case gpu::shader::Op::kSqrt:
            case gpu::shader::Op::kLog2:
            case gpu::shader::Op::kExp2:
            case gpu::shader::Op::kFloor:
            case gpu::shader::Op::kFract:
                if (!emit_sngl_unary(ins.op, ins.dst, ins.src[0])) return false;
                break;
            case gpu::shader::Op::kCeil:
                // Mesa's group: the floor plus 1 unless the source is integral (pco_map.py O_FCEIL)
                for (uint32_t c = 0; c < 4u; ++c) {
                    if (!(ins.dst.mask & (1u << c))) continue;
                    Reg sr{}, dreg{};
                    bool to_int = false;
                    uint8_t buf[32];
                    if (!resolve_src(ins.src[0], c, sr) || !to_temp(sr, sr) ||
                        !resolve_dst(ins.dst, c, ins.dst.sat, dreg, to_int) ||
                        !emit_u(buf, enc_fceil(buf, dreg, sr), "ceil register") ||
                        !finish_dst(ins.dst, c, ins.dst.sat, dreg, to_int))
                        return false;
                }
                break;
            case gpu::shader::Op::kKill: {
                // Instances collect their discard in kill_t, the visibility feedback at the end drops them
                out.uses_discard = true;
                uint8_t buf[16];
                if (ins.src[0].file == gpu::shader::File::kNone) {
                    if (!emit(buf, enc_mbyp(buf, temp(kill_t), kConstTrue))) return false;
                } else {
                    Reg cond{};
                    if (!resolve_src(ins.src[0], 0u, cond) || !to_temp(cond, cond) ||
                        !emit_u(buf, enc_logical(buf, temp(kill_t), temp(kill_t), cond, LogicOp::kOr), "discard operand"))
                        return false;
                }
                break;
            }
            default:
                if (is_scalar_op(ins.op)) {
                    if (!emit_scalar(ins)) return false;
                    break;
                }
                fail("unsupported shader op");
                return false;
            }
            if (hazard_ && !finish_hazard(ins.dst)) return false;
            reclaim_dead_temps(pc);
            recycle_scratch();
        }
        if (failed) return false;
        if (flow.open()) {
            fail("unterminated control flow");
            return false;
        }
        out.target_mask = 0u;
        for (uint32_t t = 0; t < num_targets; ++t) {
            if (target_slot[t] < 0 || out_written[target_slot[t]] != 0xfu) {
                fail("fragment output components not all written");
                return false;
            }
            out.target_mask |= 1u << t;
        }
        if (blends[0].dual_source() && (num_targets != 1u || src1_slot < 0 || out_written[src1_slot] != 0xfu)) {
            fail("dual-source blending without one target and a written second colour");
            return false;
        }
        for (uint32_t t = 0; t < num_targets; ++t) {
            if (!emit_blend(t)) return false;
            recycle_scratch();
        }
        if (kill_t != 0xffu) {
            uint8_t b[32];
            if (!emit_u(b, enc_tstz_p0(b, temp(kill_t), TstType::kU32), "discard operand") ||
                !emit_u(b, enc_alphaf(b, const_reg(0), const_reg(0), const_reg(7), Cc::kPeP0), "discard operand") ||
                !emit(b, enc_wdf(b, 0u)))
                return false;
        }
        const uint8_t pack_t = alloc_temp();
        if (pack_t == 0xffu) return false;
        uint8_t ins[16];
        for (uint32_t t = 0; t < num_targets; ++t) {
            blend = blends[t];
            const FragOut& o = blend.out;
            const uint16_t src = static_cast<uint16_t>(4u * t);
            if (blend.logic && o.fmt != OutFmt::kU8 && o.fmt != OutFmt::kInt) return fail("logic op on a target without U8 output"), false;
            if (blend.enable && o.fmt == OutFmt::kInt) return fail("blending on an integer target"), false;
            if (o.fmt == OutFmt::kU8) {
                if (!emit(ins, enc_pack_u8888(ins, temp(pack_t), temp(src)))) return false;
                if (blend.logic && !emit_logic(pack_t, t)) {
                    fail("logic op");
                    return false;
                }
                if (!emit(ins, enc_mov(ins, pixout(out_reg[t]), temp(pack_t), true))) return false;
            } else if (o.fmt == OutFmt::kF16) {
                // two channels per register (pck rpt 2 as Mesa pco_trans_nir.c:4101-4107), rtz clear
                uint8_t one_t = 0xffu;
                if (o.clamp && !const_temp(0x3f800000u, one_t)) return false;
                for (uint32_t c = 0; o.clamp && c < o.chans; ++c) {
                    const Reg r = temp(static_cast<uint16_t>(src + c));
                    if (!emit(ins, enc_mul(ins, r, r, temp(one_t), true))) return false;
                }
                for (uint32_t k = 0; 2u * k < o.chans; ++k) {
                    const uint32_t rpt = o.chans - 2u * k >= 2u ? 2u : 1u;
                    if (!emit_u(ins, enc_pck(ins, temp(pack_t), temp(static_cast<uint16_t>(src + 2u * k)), PckFmt::kF16F16, false, false, rpt), "output pack") ||
                        !emit(ins, enc_mov(ins, pixout(static_cast<uint16_t>(out_reg[t] + k)), temp(pack_t), true)))
                        return false;
                }
            } else if (o.fmt == OutFmt::kInt) {
                if (!emit_int_pack(o, src, t, pack_t)) return false;
            } else {
                if (!emit(ins, enc_mov(ins, pixout(out_reg[t]), temp(src), true))) return false;
            }
        }
        uint32_t n = enc_end_frag(ins);
        if (!emit(ins, n)) return false;
        Sink pad{out.code, FragProgram::kMaxBytes};
        if (!pad.pad16()) {
            fail("fragment code too large");
            return false;
        }
        out.temps = next_temp;
        return true;
    }
};

} // namespace

bool compile_vertex(const gpu::shader::Module& ir, VertProgram& out,
                    const FragConsts* consts) {
    out = {};
    if (ir.stage != gpu::shader::Stage::kVertex) {
        out.why = "not a vertex shader";
        return false;
    }
    if (ir.inputs.size() > 16u || ir.outputs.empty() || ir.outputs.size() > 16u) {
        out.why = "unsupported vertex IO count";
        return false;
    }
    if (ir.temps > kMaxIrTemps) {
        out.why = "too many vertex temps";
        return false;
    }
    out.input_dwords = static_cast<uint32_t>(ir.inputs.size()) * 4u;
    out.output_dwords = static_cast<uint32_t>(ir.outputs.size()) * 4u;

    auto emit = [&](const uint8_t* bytes, uint32_t n) -> bool {
        if (!n || out.bytes() + n > VertProgram::kMaxBytes || !out.code.append(bytes, n)) {
            out.why = "vertex code too large";
            return false;
        }
        return true;
    };

    // Outputs live in temps 0..output_dwords-1 (pos first in o0..o3).
    uint32_t next_temp = out.output_dwords;
    uint8_t tmap[kMaxIrTemps][4]{};
    for (uint32_t i = 0; i < kMaxIrTemps; ++i)
        for (uint32_t c = 0; c < 4u; ++c) tmap[i][c] = 0xffu;

    auto alloc_t = [&]() -> uint8_t {
        if (next_temp >= kMaxTempRegs) {
            out.why = "too many vertex temps";
            return 0xffu;
        }
        return static_cast<uint8_t>(next_temp++);
    };

    auto get_temp = [&](uint32_t idx, uint32_t comp) -> uint8_t {
        if (idx >= kMaxIrTemps || comp >= 4u) return 0xffu;
        if (tmap[idx][comp] == 0xffu) tmap[idx][comp] = alloc_t();
        return tmap[idx][comp];
    };

    bool hazard = false; // components go aside first, see dst_hazard()
    uint8_t aside[4]{};
    auto resolve_dst = [&](const gpu::shader::Dst& d, uint32_t c, Reg& r) -> bool {
        if (d.file == gpu::shader::File::kOutput) {
            if (d.index >= ir.outputs.size()) { out.why = "vertex output out of range"; return false; }
            r = temp(static_cast<uint16_t>(d.index * 4u + c));
            return true;
        }
        if (d.file == gpu::shader::File::kTemp) {
            const uint8_t t = hazard ? (aside[c] = alloc_t()) : get_temp(d.index, c);
            if (t == 0xffu) return false;
            r = temp(t);
            return true;
        }
        out.why = "unsupported vertex dst";
        return false;
    };

    auto resolve_raw = [&](const gpu::shader::Src& s, uint32_t c, Reg& r) -> bool {
        const uint32_t lane = gpu::shader::swz_comp(s.swizzle, static_cast<uint8_t>(c));
        if (s.rel != gpu::shader::kNoRel || (s.buf != 0u && s.file != gpu::shader::File::kConst)) {
            out.why = "relative vertex source";
            return false;
        }
        if (s.file == gpu::shader::File::kInput) {
            if (s.index >= ir.inputs.size()) { out.why = "vertex input out of range"; return false; }
            const uint8_t t = alloc_t();
            if (t == 0xffu) return false;
            uint8_t buf[16];
            if (!emit(buf, enc_mov(buf, temp(t), vertex_in(static_cast<uint16_t>(s.index * 4u + lane)))))
                return false;
            r = temp(t);
            return true;
        }
        if (s.file == gpu::shader::File::kTemp) {
            const uint8_t t = get_temp(s.index, lane);
            if (t == 0xffu) return false;
            r = temp(t);
            return true;
        }
        if (s.file == gpu::shader::File::kConst) {
            const uint32_t b = s.buf;
            if (!consts || b >= FragConsts::kMaxBufs || !consts->data[b]) {
                out.why = "vertex const buffer missing";
                return false;
            }
            const uint64_t off = (uint64_t{s.index} * 4u + lane) * 4u;
            if (off + 4u > consts->bytes[b]) {
                out.why = "vertex const buffer out of range";
                return false;
            }
            const uint8_t* p = consts->data[b] + off;
            uint32_t bits = uint32_t{p[0]} | (uint32_t{p[1]} << 8u) |
                            (uint32_t{p[2]} << 16u) | (uint32_t{p[3]} << 24u);
            if (s.abs) bits &= 0x7fffffffu;
            if (s.neg) bits ^= 0x80000000u;
            if (bits == 0u) { r = const_reg(kConstZero); return true; }
            if (bits == 0x3f800000u) { r = const_reg(kConstOne); return true; }
            const uint8_t t = alloc_t();
            if (t == 0xffu) return false;
            uint8_t buf[16];
            if (!emit(buf, enc_mov_imm(buf, temp(t), bits))) return false;
            r = temp(t);
            return true;
        }
        if (s.file == gpu::shader::File::kImm) {
            const uint32_t idx = s.index * 4u + lane;
            if (idx >= ir.imm.size()) return false;
            uint32_t bits = ir.imm[idx];
            if (s.abs) bits &= 0x7fffffffu;
            if (s.neg) bits ^= 0x80000000u;
            if (bits == 0u) { r = const_reg(kConstZero); return true; }
            if (bits == 0x3f800000u) { r = const_reg(kConstOne); return true; }
            const uint8_t t = alloc_t();
            if (t == 0xffu) return false;
            uint8_t buf[16];
            if (!emit(buf, enc_mov_imm(buf, temp(t), bits))) return false;
            r = temp(t);
            return true;
        }
        out.why = "unsupported vertex source";
        return false;
    };
    // Float negate / absolute value of registers: x * 1 with the source modifiers
    auto resolve_src = [&](const gpu::shader::Src& s, uint32_t c, Reg& r) -> bool {
        if (!resolve_raw(s, c, r)) return false;
        if ((!s.neg && !s.abs) || s.file == gpu::shader::File::kImm || s.file == gpu::shader::File::kConst) return true;
        const uint8_t t = alloc_t();
        uint8_t buf[16];
        if (t == 0xffu || !emit(buf, enc_mul(buf, temp(t), r, const_reg(kConstOne), false, false, s.neg, s.abs)))
            return false;
        r = temp(t);
        return true;
    };

    Sink sink{out.code, VertProgram::kMaxBytes};
    Flow flow;
    auto flow_ok = [&](bool ok) {
        if (!ok && !out.why) out.why = sink.why ? sink.why : "control flow";
        return ok;
    };
    if (has_flow(ir)) {
        const uint8_t e = alloc_t();
        if (e == 0xffu || !flow_ok(flow.begin(sink, temp(e)))) return false;
    }
    for (size_t pc = 0; pc < ir.code.size(); ++pc) {
        const gpu::shader::Inst& ins = ir.code[pc];
        uint8_t buf[40]{};
        hazard = dst_hazard(ins);
        for (uint8_t& t : aside) t = 0xffu;
        switch (ins.op) {
        case gpu::shader::Op::kNop:
            break;
        case gpu::shader::Op::kRet:
            if (flow.open() || !trailing_ret(ir, pc)) {
                out.why = "return inside control flow";
                return false;
            }
            break;
        case gpu::shader::Op::kMov:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s{}, d{};
                if (!resolve_src(ins.src[0], c, s) || !resolve_dst(ins.dst, c, d)) return false;
                if (!emit(buf, enc_mov(buf, d, s))) return false;
            }
            break;
        case gpu::shader::Op::kAdd:
        case gpu::shader::Op::kMul:
        case gpu::shader::Op::kMad:
        case gpu::shader::Op::kMin:
        case gpu::shader::Op::kMax:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, s1{}, s2{}, d{};
                if (!resolve_src(ins.src[0], c, s0) || !resolve_src(ins.src[1], c, s1) ||
                    !resolve_dst(ins.dst, c, d)) return false;
                if (ins.op == gpu::shader::Op::kMad && !resolve_src(ins.src[2], c, s2)) return false;
                uint32_t n = 0;
                if (ins.op == gpu::shader::Op::kMul) n = enc_mul(buf, d, s0, s1, ins.dst.sat);
                else if (ins.op == gpu::shader::Op::kAdd) n = enc_fma(buf, d, s0, const_reg(kConstOne), s1, ins.dst.sat);
                else if (ins.op == gpu::shader::Op::kMad) n = enc_fma(buf, d, s0, s1, s2, ins.dst.sat);
                else if (ins.op == gpu::shader::Op::kMin) n = enc_min(buf, d, s0, s1);
                else n = enc_max(buf, d, s0, s1);
                if (!emit(buf, n)) return false;
            }
            break;
        case gpu::shader::Op::kDp2:
        case gpu::shader::Op::kDp3:
        case gpu::shader::Op::kDp4: {
            const uint32_t lanes = ins.op == gpu::shader::Op::kDp2 ? 2u
                                 : ins.op == gpu::shader::Op::kDp3 ? 3u : 4u;
            const uint8_t acc = alloc_t();
            if (acc == 0xffu) return false;
            for (uint32_t k = 0; k < lanes; ++k) {
                Reg a{}, b{};
                if (!resolve_src(ins.src[0], k, a) || !resolve_src(ins.src[1], k, b)) return false;
                if (k == 0u) {
                    if (!emit(buf, enc_mul(buf, temp(acc), a, b))) return false;
                } else {
                    if (!emit(buf, enc_fma(buf, temp(acc), a, b, temp(acc)))) return false;
                }
            }
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg d{};
                if (!resolve_dst(ins.dst, c, d)) return false;
                if (!emit(buf, enc_mov(buf, d, temp(acc)))) return false;
            }
            break;
        }
        case gpu::shader::Op::kRcp:
        case gpu::shader::Op::kRsq:
        case gpu::shader::Op::kLog2:
        case gpu::shader::Op::kExp2:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, d{};
                if (!resolve_src(ins.src[0], c, s0) || !resolve_dst(ins.dst, c, d)) return false;
                const SnglOp sop = ins.op == gpu::shader::Op::kRcp ? SnglOp::kRcp
                                 : ins.op == gpu::shader::Op::kRsq ? SnglOp::kRsq
                                 : ins.op == gpu::shader::Op::kLog2 ? SnglOp::kLog2
                                 : SnglOp::kExp2;
                if (!emit(buf, enc_sngl(buf, d, s0, sop))) return false;
            }
            break;
        case gpu::shader::Op::kIf: {
            out.uses_control_flow = true;
            Reg cond{};
            if (!resolve_src(ins.src[0], 0u, cond) || !flow_ok(flow.if_(sink, cond))) return false;
            break;
        }
        case gpu::shader::Op::kElse:
            if (!flow_ok(flow.else_(sink))) return false;
            break;
        case gpu::shader::Op::kEndIf:
            if (!flow_ok(flow.endif(sink))) return false;
            break;
        case gpu::shader::Op::kLoop:
            out.uses_control_flow = true;
            if (!flow_ok(flow.loop(sink))) return false;
            break;
        case gpu::shader::Op::kBreak:
        case gpu::shader::Op::kCont:
            if (!flow_ok(flow.brk(sink, ins.op == gpu::shader::Op::kCont))) return false;
            break;
        case gpu::shader::Op::kEndLoop:
            if (!flow_ok(flow.endloop(sink))) return false;
            break;
        default: {
            if (!is_scalar_op(ins.op) || ins.op == gpu::shader::Op::kDdx || ins.op == gpu::shader::Op::kDdy) {
                out.why = "unsupported vertex op";
                return false;
            }
            const uint32_t ns = gpu::shader::op_info(ins.op).srcs;
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg sr[3] = {temp(0), temp(0), temp(0)}, d{};
                for (uint32_t k = 0; k < ns && k < 3u; ++k)
                    if (!resolve_src(int_src(ins, k), c, sr[k])) return false;
                if (!resolve_dst(ins.dst, c, d) || !sink.put(buf, enc_scalar(buf, ins.op, d, sr[0], sr[1], sr[2]))) {
                    if (!out.why) out.why = sink.why;
                    return false;
                }
            }
            break;
        }
        }
        for (uint32_t c = 0; hazard && c < 4u; ++c) {
            const uint8_t t = aside[c] == 0xffu ? 0xffu : get_temp(ins.dst.index, c);
            if (aside[c] != 0xffu && (t == 0xffu || !emit(buf, enc_mov(buf, temp(t), temp(aside[c]))))) return false;
        }
    }
    if (flow.open()) {
        out.why = "unterminated control flow";
        return false;
    }

    uint8_t end_ins[16]{};
    if (!emit(end_ins, enc_end_vert(end_ins))) return false;
    if (!sink.pad16()) { out.why = "vertex code too large"; return false; }
    out.temps = next_temp;
    return true;
}

bool out_regs(const FragOut* outs, uint32_t targets, uint8_t* reg) {
    uint32_t used = 0;
    for (uint32_t t = 0; t < targets; ++t) {
        const FragOut& o = outs[t];
        const uint32_t r = o.reg == 0xffu ? t : o.reg;
        const bool int_ok = o.bits == 8u || o.bits == 16u || o.bits == 32u || (o.bits == 10u && o.chans == 4u);
        const uint32_t size = o.fmt == OutFmt::kF16 ? (o.chans + 1u) / 2u : o.fmt == OutFmt::kInt ? int_out_regs(o) : 1u;
        const uint32_t mask = (1u << size) - 1u;
        if (!o.chans || o.chans > 4u || (o.fmt == OutFmt::kF32 && o.chans != 1u) || (o.fmt == OutFmt::kInt && !int_ok) ||
            r + size > 4u || (used >> r & mask))
            return false;
        used |= mask << r, reg[t] = static_cast<uint8_t>(r);
    }
    return true;
}

bool compile_background(uint32_t targets, const FragOut* outs, gpu::Vec<uint8_t>& code) {
    code = gpu::Vec<uint8_t>{};
    uint8_t reg[kMaxColorTargets]{};
    if (!targets || targets > kMaxColorTargets || !outs || !out_regs(outs, targets, reg)) return false;
    Sink s{code, kBackgroundMaxBytes};
    uint8_t b[32];
    for (uint32_t t = 0; t < targets; ++t) {
        const FragOut& o = outs[t];
        Smp smp;
        smp.dst = temp(4), smp.data = temp(0), smp.dim = 2u, smp.nncoords = true;
        smp.fcnorm = o.fmt != OutFmt::kInt; // integer targets: the packed words raw
        smp.image = shared(static_cast<uint16_t>(kTexStateDwords * t + 4u)), smp.sampler = shared(static_cast<uint16_t>(kTexStateDwords * t));
        if (!s.put(b, enc_mov(b, temp(0), kSrPixelX)) || !s.put(b, enc_mov(b, temp(1), kSrPixelY)) || !s.put(b, enc_smp(b, smp)))
            return false;
        const uint32_t pad = (8u - ((s.size() + 4u) & 7u)) & 7u;
        if (!s.put(b, enc_wdf(b, 0u, pad))) return false;
        if (o.fmt == OutFmt::kU8) {
            if (!s.put(b, enc_pack_u8888(b, temp(0), temp(4))) || !s.put(b, enc_mov(b, pixout(reg[t]), temp(0), true))) return false;
        } else if (o.fmt == OutFmt::kF16) {
            for (uint32_t k = 0; 2u * k < o.chans; ++k) {
                const uint32_t rpt = o.chans - 2u * k >= 2u ? 2u : 1u;
                if (!s.put(b, enc_pck(b, temp(0), temp(static_cast<uint16_t>(4u + 2u * k)), PckFmt::kF16F16, false, false, rpt)) ||
                    !s.put(b, enc_mov(b, pixout(static_cast<uint16_t>(reg[t] + k)), temp(0), true)))
                    return false;
            }
        } else if (o.fmt == OutFmt::kInt) {
            for (uint32_t k = 0; k < int_out_regs(o); ++k)
                if (!s.put(b, enc_mov(b, pixout(static_cast<uint16_t>(reg[t] + k)), temp(static_cast<uint16_t>(4u + k)), true))) return false;
        } else if (!s.put(b, enc_mov(b, pixout(reg[t]), temp(4), true))) {
            return false;
        }
    }
    return s.put(b, enc_end_frag(b)) && s.pad16();
}

bool compile_fragment(const gpu::shader::Module& ir, FragProgram& out, bool perspective,
                      const FragBlend& blend, const FragConsts* consts, uint32_t np_mask) {
    const FragBlend all[kMaxColorTargets] = {blend, blend, blend, blend};
    return compile_fragment(ir, out, perspective, all, consts, np_mask);
}

bool compile_fragment(const gpu::shader::Module& ir, FragProgram& out, bool perspective,
                      const FragBlend (&blends)[kMaxColorTargets], const FragConsts* consts, uint32_t np_mask) {
    out = {};
    out.perspective = perspective;
    out.np_mask = perspective ? np_mask & 0xfu : 0u;
    Compiler c{ir, out, blends, {}, consts};
    c.init();
    return c.run();
}

bool compile_compute(const gpu::shader::Module& ir, ComputeProgram& out) {
    using O = gpu::shader::Op;
    out = {};
    if (ir.stage != gpu::shader::Stage::kCompute) {
        out.why = "not a compute shader";
        return false;
    }
    if (ir.temps > kMaxIrTemps) {
        out.why = "too many compute temps";
        return false;
    }
    out.local_size[0] = ir.local_size[0] ? ir.local_size[0] : 1u;
    out.local_size[1] = ir.local_size[1] ? ir.local_size[1] : 1u;
    out.local_size[2] = ir.local_size[2] ? ir.local_size[2] : 1u;
    const uint32_t invocations = out.local_size[0] * out.local_size[1] * out.local_size[2];
    if (invocations > 512u) {
        out.why = "workgroup invocations exceed 512";
        return false;
    }
    if (!ir.inputs.empty()) {
        out.why = "compute invocation IDs need a PDS input program";
        return false;
    }
    if (!ir.images.empty() || !ir.arrays.empty() || ir.shared_bytes) {
        out.why = "compute images, arrays or shared memory";
        return false;
    }

    Sink sink{out.code, ComputeProgram::kMaxBytes};
    auto put = [&](const uint8_t* b, uint32_t n) {
        if (sink.put(b, n)) return true;
        if (!out.why) out.why = sink.why;
        return false;
    };

    uint32_t next_temp = 0u;
    uint8_t tmap[kMaxIrTemps][4]{};
    for (uint32_t i = 0; i < kMaxIrTemps; ++i)
        for (uint32_t c = 0; c < 4u; ++c) tmap[i][c] = 0xffu;

    // Temps come from the scratch pool, refilled after each IR instruction
    uint8_t free_pool[kMaxTempRegs];
    uint32_t free_count = 0u, pool_base = kMaxTempRegs;
    auto alloc_t = [&](uint32_t n = 1u) -> uint8_t {
        if (n == 1u && free_count) return free_pool[--free_count];
        const uint8_t run = n > 1u ? take_free_run(free_pool, free_count, next_temp, n) : 0xffu;
        if (run != 0xffu) return run;
        if (next_temp + n > kMaxTempRegs) {
            out.why = "too many compute temps";
            return 0xffu;
        }
        const uint8_t t = static_cast<uint8_t>(next_temp);
        next_temp += n;
        return t;
    };
    auto recycle_scratch = [&]() {
        bool pinned[kMaxTempRegs]{};
        for (uint32_t i = 0; i < kMaxIrTemps; ++i)
            for (uint32_t c = 0; c < 4u; ++c)
                if (tmap[i][c] < kMaxTempRegs) pinned[tmap[i][c]] = true;
        free_count = 0u;
        for (uint32_t t = next_temp; t-- > pool_base;)
            if (!pinned[t]) free_pool[free_count++] = static_cast<uint8_t>(t);
    };

    auto get_temp = [&](uint32_t idx, uint32_t comp) -> uint8_t {
        if (idx >= kMaxIrTemps || comp >= 4u) return 0xffu;
        if (tmap[idx][comp] == 0xffu) tmap[idx][comp] = alloc_t();
        return tmap[idx][comp];
    };
    // Destination components go aside first when a later one reads an earlier one, see dst_hazard()
    bool hazard = false;
    uint8_t aside[4]{};
    auto dst_temp = [&](uint32_t idx, uint32_t comp) -> uint8_t {
        return hazard ? (aside[comp] = alloc_t()) : get_temp(idx, comp);
    };

    auto resolve_src = [&](const gpu::shader::Src& s, uint32_t comp, Reg& r) -> bool {
        const uint32_t lane = gpu::shader::swz_comp(s.swizzle, static_cast<uint8_t>(comp));
        if (s.rel != gpu::shader::kNoRel || s.neg || s.abs) {
            out.why = "compute source modifiers";
            return false;
        }
        if (s.file == gpu::shader::File::kTemp) {
            const uint8_t t = get_temp(s.index, lane);
            if (t == 0xffu) return false;
            r = temp(t);
            return true;
        }
        if (s.file == gpu::shader::File::kImm) {
            const uint32_t idx = s.index * 4u + lane;
            if (idx >= ir.imm.size()) return false;
            const uint32_t bits = ir.imm[idx];
            if (bits <= 31u) { r = const_reg(static_cast<uint16_t>(bits)); return true; }
            if (bits == 0x3f800000u) { r = const_reg(kConstOne); return true; }
            const uint8_t t = alloc_t();
            if (t == 0xffu) return false;
            uint8_t ins[16];
            if (!put(ins, enc_mov_imm(ins, temp(t), bits))) return false;
            r = temp(t);
            return true;
        }
        out.why = "unsupported compute source";
        return false;
    };

    // Storage buffer base addresses: shared registers 2 unit (low) and 2 unit + 1 (high, copied to a temp for s1)
    uint8_t base_hi[8];
    for (uint32_t u = 0; u < 8u; ++u) base_hi[u] = 0xffu;
    for (const gpu::shader::Inst& i : ir.code) {
        if (i.op != O::kLdG && i.op != O::kStG && i.op != O::kAtomG) continue;
        if (i.unit >= 8u) {
            out.why = "compute storage buffer unit out of range";
            return false;
        }
        if (base_hi[i.unit] != 0xffu) continue;
        out.sbuf_mask |= 1u << i.unit;
        if (out.shared_dwords < (i.unit + 1u) * 2u) out.shared_dwords = (i.unit + 1u) * 2u;
        uint8_t b[16];
        if ((base_hi[i.unit] = alloc_t()) == 0xffu ||
            !put(b, enc_mov(b, temp(base_hi[i.unit]), shared(static_cast<uint16_t>(2u * i.unit + 1u)))))
            return false;
    }
    // Address pair of byte offset off + 4 comp in buffer unit at blk, blk + 1
    auto address = [&](uint32_t unit, Reg off, uint32_t comp, uint8_t blk) -> bool {
        uint8_t b[32];
        if (comp) {
            if (!put(b, enc_imadd32(b, temp(blk), off, const_reg(1), const_reg(static_cast<uint16_t>(4u * comp))))) return false;
            off = temp(blk);
        }
        return put(b, enc_add64_32(b, temp(blk), temp(static_cast<uint16_t>(blk + 1u)),
                                   shared(static_cast<uint16_t>(2u * unit)), temp(base_hi[unit]), off));
    };
    auto wait = [&]() {
        uint8_t b[8];
        return put(b, enc_wdf(b, 0u));
    };

    Flow flow;
    auto flow_ok = [&](bool ok) {
        if (!ok && !out.why) out.why = sink.why ? sink.why : "control flow";
        return ok;
    };
    if (has_flow(ir)) {
        const uint8_t e = alloc_t();
        if (e == 0xffu || !flow_ok(flow.begin(sink, temp(e)))) return false;
    }

    pool_base = next_temp;
    for (size_t pc = 0; pc < ir.code.size(); ++pc) {
        const auto& ins = ir.code[pc];
        uint8_t buf[40]{};
        hazard = dst_hazard(ins);
        for (uint8_t& t : aside) t = 0xffu;
        switch (ins.op) {
        case O::kNop:
            break;
        case O::kRet:
            if (flow.open() || !trailing_ret(ir, pc)) {
                out.why = "return inside control flow";
                return false;
            }
            break;
        case O::kMov:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s{};
                if (!resolve_src(ins.src[0], c, s)) return false;
                const uint8_t d = dst_temp(ins.dst.index, c);
                if (d == 0xffu || !put(buf, enc_mbyp(buf, temp(d), s))) return false;
            }
            break;
        case O::kAdd:
        case O::kMul:
        case O::kMin:
        case O::kMax:
        case O::kMad:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, s1{}, s2{};
                if (!resolve_src(ins.src[0], c, s0) || !resolve_src(ins.src[1], c, s1)) return false;
                if (ins.op == O::kMad && !resolve_src(ins.src[2], c, s2)) return false;
                const uint8_t d = dst_temp(ins.dst.index, c);
                if (d == 0xffu) return false;
                uint32_t n = 0;
                if (ins.op == O::kMul) n = enc_mul(buf, temp(d), s0, s1, ins.dst.sat);
                else if (ins.op == O::kAdd) n = enc_fma(buf, temp(d), s0, const_reg(kConstOne), s1, ins.dst.sat);
                else if (ins.op == O::kMad) n = enc_fma(buf, temp(d), s0, s1, s2, ins.dst.sat);
                else n = enc_minmax(buf, temp(d), s0, s1, ins.op == O::kMax, TstType::kF32);
                if (!put(buf, n)) return false;
            }
            break;
        case O::kRcp:
        case O::kRsq:
        case O::kLog2:
        case O::kExp2:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{};
                if (!resolve_src(ins.src[0], c, s0)) return false;
                const uint8_t d = dst_temp(ins.dst.index, c);
                if (d == 0xffu) return false;
                const SnglOp sop = ins.op == O::kRcp ? SnglOp::kRcp : ins.op == O::kRsq ? SnglOp::kRsq
                                 : ins.op == O::kLog2 ? SnglOp::kLog2 : SnglOp::kExp2;
                if (!put(buf, enc_sngl(buf, temp(d), s0, sop))) return false;
            }
            break;
        case O::kLdG: {
            // One burst up to the highest component, then the masked components
            uint32_t chans = 0u;
            for (uint32_t c = 0; c < 4u; ++c)
                if (ins.dst.mask & (1u << c)) chans = c + 1u;
            Reg off{};
            const uint8_t blk = alloc_t(2u), data = alloc_t(4u);
            if (!chans || blk == 0xffu || data == 0xffu || !resolve_src(ins.src[0], 0u, off) ||
                !address(ins.unit, off, 0u, blk) || !put(buf, enc_ld(buf, temp(data), temp(blk), chans, 0u)) || !wait())
                return false;
            for (uint32_t c = 0; c < chans; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                const uint8_t d = dst_temp(ins.dst.index, c);
                if (d == 0xffu || !put(buf, enc_mbyp(buf, temp(d), temp(static_cast<uint16_t>(data + c))))) return false;
            }
            break;
        }
        case O::kStG: {
            // Runs of consecutive components, each {address low, high, data..}
            Reg off{};
            if (!resolve_src(ins.src[0], 0u, off)) return false;
            for (uint32_t c = 0; c < 4u;) {
                if (!(ins.dst.mask & (1u << c))) {
                    ++c;
                    continue;
                }
                uint32_t n = 0u;
                while (c + n < 4u && (ins.dst.mask & (1u << (c + n)))) ++n;
                const uint8_t blk = alloc_t(2u + n);
                if (blk == 0xffu || !address(ins.unit, off, c, blk)) return false;
                for (uint32_t k = 0; k < n; ++k) {
                    Reg v{};
                    if (!resolve_src(ins.src[1], c + k, v) ||
                        !put(buf, enc_mbyp(buf, temp(static_cast<uint16_t>(blk + 2u + k)), v)))
                        return false;
                }
                if (!put(buf, enc_st32(buf, temp(static_cast<uint16_t>(blk + 2u)), temp(blk), n, 0u)) || !wait()) return false;
                c += n;
            }
            break;
        }
        case O::kAtomG: {
            static constexpr DmaAtom kAtom[] = {DmaAtom::kAdd, DmaAtom::kIMin, DmaAtom::kIMax, DmaAtom::kUMin,
                                                DmaAtom::kUMax, DmaAtom::kAnd,  DmaAtom::kOr,   DmaAtom::kXor,
                                                DmaAtom::kXchg};
            const uint32_t a = static_cast<uint32_t>(ins.atom);
            if (a >= sizeof kAtom / sizeof kAtom[0]) {
                out.why = "compare and exchange atomics";
                return false;
            }
            Reg off{}, v{};
            const uint8_t blk = alloc_t(3u), old = alloc_t();
            if (blk == 0xffu || old == 0xffu || !resolve_src(ins.src[0], 0u, off) || !resolve_src(ins.src[1], 0u, v) ||
                !address(ins.unit, off, 0u, blk) || !put(buf, enc_mbyp(buf, temp(static_cast<uint16_t>(blk + 2u)), v)) ||
                !put(buf, enc_atomic(buf, temp(old), temp(blk), kAtom[a], 0u)) || !wait())
                return false;
            if (ins.dst.file == gpu::shader::File::kTemp && (ins.dst.mask & 1u)) {
                const uint8_t d = dst_temp(ins.dst.index, 0u);
                if (d == 0xffu || !put(buf, enc_mbyp(buf, temp(d), temp(old)))) return false;
            }
            break;
        }
        case O::kIf: {
            out.uses_control_flow = true;
            Reg cond{};
            if (!resolve_src(ins.src[0], 0u, cond) || !flow_ok(flow.if_(sink, cond))) return false;
            break;
        }
        case O::kElse:
            if (!flow_ok(flow.else_(sink))) return false;
            break;
        case O::kEndIf:
            if (!flow_ok(flow.endif(sink))) return false;
            break;
        case O::kLoop:
            out.uses_control_flow = true;
            if (!flow_ok(flow.loop(sink))) return false;
            break;
        case O::kBreak:
        case O::kCont:
            if (!flow_ok(flow.brk(sink, ins.op == O::kCont))) return false;
            break;
        case O::kEndLoop:
            if (!flow_ok(flow.endloop(sink))) return false;
            break;
        case O::kBarrier:
            // One task runs up to 32 instances in lockstep: no barrier needed (Mesa pco_nir_sync.c:42-88)
            if (invocations > 32u) {
                out.why = "workgroup barrier over 32 invocations";
                return false;
            }
            break;
        case O::kMemBar:
            break; // every memory access is waited for at once
        default: {
            if (!is_scalar_op(ins.op) || ins.op == O::kDdx || ins.op == O::kDdy) {
                out.why = "unsupported compute op";
                return false;
            }
            const uint32_t ns = gpu::shader::op_info(ins.op).srcs;
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg sr[3] = {temp(0), temp(0), temp(0)};
                for (uint32_t k = 0; k < ns && k < 3u; ++k)
                    if (!resolve_src(int_src(ins, k), c, sr[k])) return false;
                const uint8_t d = dst_temp(ins.dst.index, c);
                if (d == 0xffu || !put(buf, enc_scalar(buf, ins.op, temp(d), sr[0], sr[1], sr[2]))) return false;
            }
            break;
        }
        }
        for (uint32_t k = 0; hazard && k < 4u; ++k) {
            const uint8_t t = aside[k] == 0xffu ? 0xffu : get_temp(ins.dst.index, k);
            if (aside[k] != 0xffu && (t == 0xffu || !put(buf, enc_mbyp(buf, temp(t), temp(aside[k]))))) return false;
        }
        recycle_scratch();
    }
    if (flow.open()) {
        out.why = "unterminated control flow";
        return false;
    }

    uint8_t end_ins[16]{};
    if (!put(end_ins, enc_end_frag(end_ins))) return false;
    if (!sink.pad16()) { out.why = "compute code too large"; return false; }
    out.temps = next_temp;
    return true;
}

} // namespace pvr::rogue::usc
