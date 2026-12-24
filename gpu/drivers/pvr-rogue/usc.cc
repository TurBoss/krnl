// PowerVR Rogue BXE-4-32 USC instruction encoder and small fragment shader emitter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/usc.h"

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
// PIX_ITER_W operand layouts.
constexpr Range kPixDst[] = {{43, 2}, {54, 1}, {34, 3}, {41, 2}, {53, 6}};
constexpr Range kPixCoeff[] = {{59, 1}, {76, 1}, {94, 1}, {57, 1}, {74, 1}, {93, 6}};
constexpr Range kPixW[] = {{63, 1}, {71, 2}, {62, 2}, {69, 6}};
constexpr Range kPixCount[] = {{99, 4}};
// MOV_IMM immediate lanes.
constexpr Range kImmRanges[] = {{71, 8}, {79, 8}, {87, 8}, {95, 8}};
// PIX_ITER_W drc operand mapping sits in a different position than the source.
constexpr Range kPixDrc[] = {{59, 1}};
constexpr Range kSat[] = {{100, 1}};
constexpr Range kOlchk[] = {{115, 1}};
constexpr Range kFmaSat[] = {{104, 1}};
constexpr Range kMulSat[] = {{108, 1}};

} // namespace

uint32_t enc_nop(uint8_t* out) {
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0x6e, 0x00, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 8);
    return 8;
}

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
                  uint32_t perspective_ctrl, Reg wcoeff, bool sat) {
    // Vendor BXE 8-byte DITR fetch with scheduled WDF (see captured
    // FFTB-generated Gouraud shader: 04 80 78 <dst> <coeff|pc> <wcf|mode> <count> <flags>).
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0x78, 0x00, 0x00, 0x00, 0x10, 0x08};
    copy_base(out, kBase, 8);
    out[3] = static_cast<uint8_t>(dst.num);
    out[4] = static_cast<uint8_t>(((coeff.num / 4u) << 2u) | (perspective_ctrl & 3u));
    out[5] = static_cast<uint8_t>(((wcoeff.num / 4u) << 2u) | 0u); // pixel mode
    out[6] = static_cast<uint8_t>(((count & 15u) << 4u));
    out[7] = static_cast<uint8_t>(0x08u | ((drc & 1u) << 1u) | (sat ? 1u : 0u));
    return 8;
}

uint32_t enc_pixiter_w(uint8_t* out, Reg dst, uint32_t drc, Reg c, Reg wc,
                       uint32_t components, bool sat) {
    static constexpr uint8_t kBase[16] = {0x48, 0x20, 0xb0, 0x01, 0x80, 0x40, 0x80, 0x00,
                                          0x00, 0x80, 0x00, 0x00, 0x00, 0xff, 0xf1, 0xff};
    copy_base(out, kBase, 16);
    if (sat) distribute(1u, kSat, 1, 16, out);
    // The Python/Mesa encoder uses operand index 0 as dst r3_11, index 1 as
    // drc, index 2 as coeff r3_8, index 3 as wcoeff r3_8 and index 4 count.
    distribute(reg311(dst), kPixDst, 5, 16, out);
    distribute(drc, kPixDrc, 1, 16, out);
    // coefficient registers use r3_8 layout (bits 59.. etc.)
    distribute(reg38(c), kPixCoeff, 6, 16, out);
    distribute(reg38(wc), kPixW, 4, 16, out);
    distribute(components & 15u, kPixCount, 1, 16, out);
    return 16;
}

uint32_t enc_max(uint8_t* out, Reg dst, Reg s0, Reg s1) {
    static constexpr uint8_t kBase[16] = {0x68, 0x42, 0xd0, 0x3c, 0xfa, 0x10, 0x87, 0x80,
                                          0xc0, 0x80, 0x10, 0x00, 0x32, 0x80, 0x00, 0xff};
    copy_base(out, kBase, 16);
    put311(out, 16, reg311(dst), kMaxDst311, 5);
    distribute(reg311(s0), kSrc311, 7, 16, out);
    put28(out, 16, s1, kSrc28, 5);
    return 16;
}

uint32_t enc_min(uint8_t* out, Reg dst, Reg s0, Reg s1) {
    static constexpr uint8_t kBase[16] = {0x68, 0x42, 0xd0, 0x3c, 0xf0, 0x11, 0x87, 0x80,
                                          0xc0, 0x80, 0x10, 0x00, 0x32, 0x80, 0x00, 0xff};
    copy_base(out, kBase, 16);
    put311(out, 16, reg311(dst), kMaxDst311, 5);
    distribute(reg311(s0), kSrc311, 7, 16, out);
    put28(out, 16, s1, kSrc28, 5);
    return 16;
}

uint32_t enc_pack_u8888(uint8_t* out, Reg dst, Reg src) {
    static constexpr uint8_t kBase[16] = {0x58, 0x92, 0x06, 0x9c, 0x20, 0x80, 0x00, 0x00,
                                          0x00, 0x2c, 0x80, 0x00, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    distribute(reg311(dst), kDst311, 5, 16, out);
    distribute(reg311(src), kSrc311b, 5, 16, out);
    return 16;
}

uint32_t enc_unpck_u8888(uint8_t* out, Reg dst) {
    if (dst.bank != 1u || dst.num > 63u) return 0u;
    static constexpr uint8_t kBase[16] = {0x38, 0x8a, 0x06, 0x9c, 0x20, 0x20, 0x00, 0x00,
                                          0x00, 0xff, 0xf3, 0xff, 0xff, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    out[8] = static_cast<uint8_t>(0x40u | dst.num);
    return 16;
}

uint32_t enc_mov(uint8_t* out, Reg dst, Reg src, bool olchk) {
    static constexpr uint8_t kBase[16] = {0x48, 0x42, 0xd0, 0x3f, 0x87, 0x80, 0x00, 0x00,
                                          0x00, 0x00, 0x80, 0x00, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    if (olchk) distribute(1u, kOlchk, 1, 16, out);
    distribute(reg311(dst), kDst311, 5, 16, out);
    distribute(reg311(src), kSrc311b, 5, 16, out);
    return 16;
}

uint32_t enc_mov_imm(uint8_t* out, Reg dst, uint32_t imm) {
    static constexpr uint8_t kBase[16] = {0x88, 0x92, 0x40, 0x91, 0x00, 0x00, 0x00, 0x00,
                                          0x00, 0x00, 0x80, 0x00, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    distribute(reg311(dst), kDst311, 5, 16, out);
    distribute(imm, kImmRanges, 4, 16, out);
    return 16;
}

uint32_t enc_fma(uint8_t* out, Reg dst, Reg s0, Reg s1, Reg s2, bool sat,
                 bool s0_neg, bool s0_abs) {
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

uint32_t enc_mul(uint8_t* out, Reg dst, Reg s0, Reg s1, bool sat, bool s0_flr) {
    static constexpr uint8_t kBase[16] = {0x28, 0x02, 0x40, 0x80, 0xc0, 0x80, 0x00, 0x00,
                                          0x00, 0x80, 0x00, 0xff, 0xf2, 0xff, 0xff, 0xff};
    copy_base(out, kBase, 16);
    if (sat) distribute(1u, kMulSat, 1, 16, out);
    // main struct byte 0 low bit: FMUL source-0 floor modifier (s0flr).
    if (s0_flr) out[2] |= 0x01u;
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

uint32_t enc_atst(uint8_t* out, uint32_t drc, Reg src, Reg ref, uint32_t cmp_mode) {
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0x1a, 0x00, 0x00, 0x00, 0x00, 0xff};
    copy_base(out, kBase, 8u);
    out[3] = static_cast<uint8_t>(((drc & 1u) << 7u) | ((cmp_mode & 7u) << 4u) | (src.bank & 7u));
    out[4] = static_cast<uint8_t>(src.num & 0xffu);
    out[5] = static_cast<uint8_t>(((ref.bank & 7u) << 4u) | ((src.num >> 8u) & 7u));
    out[6] = static_cast<uint8_t>(ref.num & 0xffu);
    return 8u;
}

uint32_t enc_depthf(uint8_t* out) {
    static constexpr uint8_t kBase[4] = {0x02, 0x80, 0x1b, 0xff};
    copy_base(out, kBase, 4u);
    return 4u;
}

uint32_t enc_ld(uint8_t* out, uint32_t drc, Reg dst, Reg addr_lo, uint32_t burst_len) {
    if (burst_len == 0u || burst_len > 16u) return 0u;
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0x10, 0x00, 0x00, 0x00, 0x00, 0xff};
    copy_base(out, kBase, 8u);
    out[3] = static_cast<uint8_t>(((drc & 1u) << 7u) | (((burst_len - 1u) & 0xfu) << 3u) | (dst.bank & 7u));
    out[4] = static_cast<uint8_t>(dst.num & 0xffu);
    out[5] = static_cast<uint8_t>(((addr_lo.bank & 7u) << 4u) | ((dst.num >> 8u) & 7u));
    out[6] = static_cast<uint8_t>(addr_lo.num & 0xffu);
    return 8u;
}

uint32_t enc_st(uint8_t* out, uint32_t drc, Reg src, Reg addr_lo, uint32_t burst_len) {
    if (burst_len == 0u || burst_len > 16u) return 0u;
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0x11, 0x00, 0x00, 0x00, 0x00, 0xff};
    copy_base(out, kBase, 8u);
    out[3] = static_cast<uint8_t>(((drc & 1u) << 7u) | (((burst_len - 1u) & 0xfu) << 3u) | (src.bank & 7u));
    out[4] = static_cast<uint8_t>(src.num & 0xffu);
    out[5] = static_cast<uint8_t>(((addr_lo.bank & 7u) << 4u) | ((src.num >> 8u) & 7u));
    out[6] = static_cast<uint8_t>(addr_lo.num & 0xffu);
    return 8u;
}

uint32_t enc_barrier(uint8_t* out) {
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0x6c, 0x01, 0x02, 0x80, 0x6b, 0xff};
    copy_base(out, kBase, 8u);
    return 8u;
}

uint32_t enc_end_compute(uint8_t* out) {
    return enc_end_frag(out);
}

uint32_t enc_cndst(uint8_t* out, Reg cond) {
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0xc0, 0x00, 0x00, 0x00, 0xf1, 0xff};
    copy_base(out, kBase, 8u);
    out[3] = static_cast<uint8_t>(cond.bank & 7u);
    out[4] = static_cast<uint8_t>(cond.num & 0xffu);
    out[5] = static_cast<uint8_t>((cond.num >> 8u) & 7u);
    return 8u;
}

uint32_t enc_cndef(uint8_t* out) {
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0xc1, 0x00, 0x00, 0x00, 0xf1, 0xff};
    copy_base(out, kBase, 8u);
    return 8u;
}

uint32_t enc_cndend(uint8_t* out) {
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0xc2, 0x00, 0x00, 0x00, 0xf1, 0xff};
    copy_base(out, kBase, 8u);
    return 8u;
}

uint32_t enc_br(uint8_t* out, int32_t rel_bytes) {
    static constexpr uint8_t kBase[8] = {0x04, 0x80, 0x60, 0x00, 0x00, 0x00, 0x00, 0xff};
    copy_base(out, kBase, 8u);
    const uint32_t off = static_cast<uint32_t>(rel_bytes);
    out[3] = static_cast<uint8_t>(off & 0xffu);
    out[4] = static_cast<uint8_t>((off >> 8u) & 0xffu);
    out[5] = static_cast<uint8_t>((off >> 16u) & 0xffu);
    out[6] = static_cast<uint8_t>((off >> 24u) & 0xffu);
    return 8u;
}

uint32_t enc_ialu(uint8_t* out, Reg dst, Reg src0, Reg src1, IntOp op) {
    static constexpr uint8_t kBase[16] = {
        0x68, 0x42, 0xb0, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0xf2, 0xff, 0xff, 0xff,
    };
    copy_base(out, kBase, 16u);
    out[3] = static_cast<uint8_t>(op);
    out[4] = static_cast<uint8_t>(dst.bank & 7u);
    out[5] = static_cast<uint8_t>(dst.num & 0xffu);
    out[6] = static_cast<uint8_t>((dst.num >> 8u) & 7u);
    out[7] = static_cast<uint8_t>(src0.bank & 7u);
    out[8] = static_cast<uint8_t>(src0.num & 0xffu);
    out[9] = static_cast<uint8_t>(src1.bank & 7u);
    out[10] = static_cast<uint8_t>(src1.num & 0xffu);
    out[11] = static_cast<uint8_t>(((src0.num >> 8u) & 7u) | (((src1.num >> 8u) & 7u) << 4u));
    return 16u;
}

uint32_t enc_tst(uint8_t* out, Reg dst, Reg src0, Reg src1, CmpOp op) {
    static constexpr uint8_t kBase[16] = {
        0x68, 0x42, 0xd4, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0xf2, 0xff, 0xff, 0xff,
    };
    copy_base(out, kBase, 16u);
    out[3] = static_cast<uint8_t>(op);
    out[4] = static_cast<uint8_t>(dst.bank & 7u);
    out[5] = static_cast<uint8_t>(dst.num & 0xffu);
    out[6] = static_cast<uint8_t>((dst.num >> 8u) & 7u);
    out[7] = static_cast<uint8_t>(src0.bank & 7u);
    out[8] = static_cast<uint8_t>(src0.num & 0xffu);
    out[9] = static_cast<uint8_t>(src1.bank & 7u);
    out[10] = static_cast<uint8_t>(src1.num & 0xffu);
    out[11] = static_cast<uint8_t>(((src0.num >> 8u) & 7u) | (((src1.num >> 8u) & 7u) << 4u));
    return 16u;
}

uint32_t enc_sel(uint8_t* out, Reg dst, Reg cond, Reg src1, Reg src2) {
    static constexpr uint8_t kBase[16] = {
        0x68, 0x42, 0xd8, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0xf2, 0xff, 0xff, 0xff,
    };
    copy_base(out, kBase, 16u);
    out[3] = static_cast<uint8_t>(dst.bank & 7u);
    out[4] = static_cast<uint8_t>(dst.num & 0xffu);
    out[5] = static_cast<uint8_t>(cond.bank & 7u);
    out[6] = static_cast<uint8_t>(cond.num & 0xffu);
    out[7] = static_cast<uint8_t>(src1.bank & 7u);
    out[8] = static_cast<uint8_t>(src1.num & 0xffu);
    out[9] = static_cast<uint8_t>(src2.bank & 7u);
    out[10] = static_cast<uint8_t>(src2.num & 0xffu);
    out[11] = static_cast<uint8_t>(((dst.num >> 8u) & 3u) | (((cond.num >> 8u) & 3u) << 2u) |
                                   (((src1.num >> 8u) & 3u) << 4u) | (((src2.num >> 8u) & 3u) << 6u));
    return 16u;
}

uint32_t enc_dsx(uint8_t* out, Reg dst, Reg src) {
    static constexpr uint8_t kBase[8] = {0x24, 0x02, 0x90, 0x00, 0x00, 0x00, 0x40, 0xff};
    copy_base(out, kBase, 8u);
    out[3] = static_cast<uint8_t>((dst.bank & 7u) | ((src.bank & 7u) << 4u));
    out[4] = static_cast<uint8_t>(dst.num & 0xffu);
    out[5] = static_cast<uint8_t>(src.num & 0xffu);
    return 8u;
}

uint32_t enc_dsy(uint8_t* out, Reg dst, Reg src) {
    static constexpr uint8_t kBase[8] = {0x24, 0x02, 0x91, 0x00, 0x00, 0x00, 0x40, 0xff};
    copy_base(out, kBase, 8u);
    out[3] = static_cast<uint8_t>((dst.bank & 7u) | ((src.bank & 7u) << 4u));
    out[4] = static_cast<uint8_t>(dst.num & 0xffu);
    out[5] = static_cast<uint8_t>(src.num & 0xffu);
    return 8u;
}

uint32_t enc_smp3d(uint8_t* out, Reg dst, uint32_t drc, Reg coord, Reg image,
                   Reg sampler, uint32_t channels, SmpLodMode lod_mode,
                   bool is_3d_or_cube, bool nncoords) {
    if (channels == 0u || channels > 4u || drc > 1u) return 0u;
    static constexpr uint8_t kBase[16] = {
        0x58, 0x20, 0xf4, 0x5c, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0xf1, 0xff, 0xff,
    };
    copy_base(out, kBase, 16u);
    out[2] = static_cast<uint8_t>(0xc4u | ((channels - 1u) << 4u) | (is_3d_or_cube ? 0x02u : 0x00u));
    out[3] = static_cast<uint8_t>(0x50u | ((static_cast<uint32_t>(lod_mode) & 7u) << 1u) | (drc & 1u));
    out[4] = static_cast<uint8_t>(nncoords ? 0x08u : 0x00u);
    out[5] = static_cast<uint8_t>(dst.num & 0xffu);
    out[6] = static_cast<uint8_t>(coord.num & 0xffu);
    out[7] = static_cast<uint8_t>(image.num & 0xffu);
    out[8] = static_cast<uint8_t>(sampler.num & 0xffu);
    out[9] = static_cast<uint8_t>(((dst.num >> 8u) & 3u) | (((coord.num >> 8u) & 3u) << 2u) |
                                  (((image.num >> 8u) & 3u) << 4u) | (((sampler.num >> 8u) & 3u) << 6u));
    return 16u;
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
enum Oporg : uint8_t { kOpP0 = 0, kOpP2 = 1, kOpBe = 2, kOpP0P1 = 3, kOpP0P2 = 4 };

// Main ALU group: header, phases from the backend down, sources, ISS, destinations, word padding (pco_binary.c)
struct Group {
    Oporg oporg = kOpP0;
    uint32_t rpt = 1u;
    uint8_t instr[kPhases][5]{};
    uint8_t len[kPhases]{};
    Slot lo[3], up[3], w0, w1;
    int mux = -1;
    uint8_t iss = 0;

    uint32_t encode(uint8_t* out) const {
        if (rpt < 1u || rpt > 4u) return 0u;
        const bool brief = rpt == 1u;
        uint8_t buf[40]{};
        uint32_t at = brief ? 2u : 3u, da = at;
        for (uint32_t p = kPhases; p-- > 0u;) {
            for (uint32_t i = 0; i < len[p]; ++i) buf[at++] = instr[p][i];
            if (p > kP1) da += len[p];
        }
        uint32_t n = enc_srcs(buf + at, lo, mux, false);
        if (!n) return 0u;
        at += n;
        if (!(n = enc_srcs(buf + at, up, -1, true))) return 0u;
        at += n;
        buf[at++] = iss;
        n = enc_dsts(buf + at, w0, w1);
        if ((w0.set || w1.set) && !n) return 0u;
        at += n;
        if (at & 1u) buf[at++] = 0xffu;
        if (at > 32u || da > 15u) return 0u;
        buf[0] = static_cast<uint8_t>((da << 4u) | ((at / 2u) & 15u));
        buf[1] = static_cast<uint8_t>((brief ? 0u : 0x80u) | (oporg << 4u) | (w1.set ? 4u : 0u) | (w0.set ? 2u : 0u));
        if (!brief) buf[2] = static_cast<uint8_t>((rpt - 1u) << 1u);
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
    g.lo[0] = slot(src), g.mux = 0; // is0 = s0 feeds fte, read by pck through is3
    g.iss = 0x2cu;                  // is4 = ft2, is3 = fte
    g.w0 = slot(dst);
    return g.encode(out);
}

uint32_t enc_unpck(uint8_t* out, Reg dst, Reg src, PckFmt fmt, bool scale_rtz) {
    Group g;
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
    be[2] = static_cast<uint8_t>((s.pplod ? 0x80u : 0u) | (s.nncoords ? 0x08u : 0u) | (s.tao ? 0x01u : 0u));
    be[3] = extc ? 0x80u : 0u;
    be[4] = s.integer ? 0x02u : 0u;
    g.len[kPBackend] = static_cast<uint8_t>(extc ? 5u : exta ? 3u : 2u);
    g.lo[0] = slot(s.image), g.lo[1] = slot(s.data), g.lo[2] = slot(s.sampler);
    g.up[0] = slot(const_reg(0)), g.up[1] = slot(s.dst);
    return g.encode(out);
}

namespace {

constexpr uint32_t kMaxIrTemps = 64u;
constexpr uint32_t kMaxTempRegs = 240u;

struct Compiler {
    const gpu::shader::Module& ir;
    FragProgram& out;
    const FragBlend& blend;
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
    bool input_loaded[4][4]{};
    uint8_t input_temp[4][4]{};
    uint32_t next_temp = 4;
    uint32_t num_targets = 1;
    uint32_t out_written[kMaxColorTargets]{};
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
        uint32_t loop_depth = 0u;
        uint32_t loop_end_pc[8]{};
        for (uint32_t pc = 0; pc < ir.code.size(); ++pc) {
            const auto& ins = ir.code[pc];
            if (ins.op == gpu::shader::Op::kLoop && loop_depth < 8u) {
                uint32_t d = 1u, end_pc = static_cast<uint32_t>(ir.code.size());
                for (uint32_t q = pc + 1u; q < ir.code.size(); ++q) {
                    if (ir.code[q].op == gpu::shader::Op::kLoop) ++d;
                    else if (ir.code[q].op == gpu::shader::Op::kEndLoop && --d == 0u) {
                        end_pc = q + 1u;
                        break;
                    }
                }
                loop_end_pc[loop_depth++] = end_pc;
            } else if (ins.op == gpu::shader::Op::kEndLoop && loop_depth > 0u) {
                --loop_depth;
            }
            const uint32_t live_until = loop_depth > 0u ? loop_end_pc[loop_depth - 1u] : (pc + 1u);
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
        if (next_temp + count > kMaxTempRegs) {
            fail("too many temps");
            return 0xffu;
        }
        const uint8_t base = static_cast<uint8_t>(next_temp);
        next_temp += count;
        return base;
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
        if (!n || out.bytes + n > FragProgram::kMaxBytes) {
            fail("fragment code too large");
            return false;
        }
        for (uint32_t i = 0; i < n; ++i) out.code[out.bytes + i] = bytes[i];
        out.bytes += n;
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
        if (!input_loaded[input][vcomp]) {
            const uint8_t t = alloc_temp();
            if (t == 0xffu) return false;
            uint8_t ins[16];
            const uint16_t cidx = coeff_index(input, vcomp);
            const uint32_t pctrl = out.perspective ? (vcomp == 0u ? 2u : 3u) : 0u;
            uint32_t n = enc_ditr(ins, temp(t), 0u, coeff(cidx), 1u, pctrl, coeff(0u));
            if (!emit(ins, n)) return false;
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
        const uint32_t pctrl = out.perspective ? (vcomp == 0u ? 2u : 3u) : 0u;
        uint32_t n = enc_ditr(ins, temp(dst_temp), 0u, coeff(cidx), 1u, pctrl, coeff(0u));
        if (!emit(ins, n)) return false;
        return true;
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
        if (!in_control_flow) {
            for (uint32_t i = 0; i < imm_cache_n; ++i) {
                if (imm_cache_bits[i] == bits) {
                    result = temp(imm_cache_reg[i]);
                    return true;
                }
            }
        }
        const uint8_t t = alloc_temp();
        if (t == 0xffu) return false;
        uint8_t ins[16];
        const uint32_t n = enc_mov_imm(ins, temp(t), bits);
        if (!emit(ins, n)) return false;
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
        const uint32_t n = enc_mov(ins, temp(t), r);
        if (!emit(ins, n)) return false;
        if (r.bank == 0u && r.num == kConstOne) one_tmp = t;
        else if (r.bank == 0u && r.num == kConstZero) zero_tmp = t;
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
        if (!const_temp(0x3f800000u, one_tmp) || !const_temp(0u, zero_tmp)) return false;
        const uint8_t t = alloc_temp();
        if (t == 0xffu) return false;
        uint8_t ins[16];
        const uint32_t n = enc_fma(ins, temp(t), raw, temp(one_tmp), temp(zero_tmp),
                                   false, neg, abs);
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
                if (oidx >= num_targets) {
                    fail("output index out of range");
                    return false;
                }
                uint8_t ins3[16]{};
                const uint32_t mn = enc_mov(ins3, temp(static_cast<uint16_t>(4u * oidx + c)),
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
        const uint32_t dims = tt == TT::k1D || tt == TT::k1DArray ? 1u : 2u;
        Reg one{};
        if (!to_temp(const_reg(kConstOne), one)) return false;
        for (uint32_t c = 0; c < 4u; ++c) {
            const uint8_t r = static_cast<uint8_t>(res + c);
            uint32_t word = 0u;
            if (c < dims) word = c == 0u ? kMetaWidth : kMetaHeight;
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
        if (sm->ret != gpu::shader::TexRet::kFloat) {
            fail("unsupported sampler target or return type");
            return false;
        }
        if (in.offset[0] || in.offset[1] || in.offset[2]) {
            fail("texture offset unsupported");
            return false;
        }
        const bool array = tt == TT::k1DArray || tt == TT::k2DArray;
        out.uses_texture = true;
        out.texture_unit = in.unit;
        out.texture_mask |= 1u << in.unit;
        if (in.op == O::kTxs) {
            if (tt == TT::k3D) {
                fail("3D texture size");
                return false;
            }
            return emit_tex_size(in, tt);
        }
        if ((in.op == O::kTxp && (array || tt == TT::kCube)) || (in.op == O::kTxd && tt == TT::kCube) ||
            (in.op == O::kTxf && tt == TT::kCube)) {
            fail("unsupported texture op for the target");
            return false;
        }
        const bool fetch = in.op == O::kTxf;
        uint32_t lod_words = 0u;
        if (in.op == O::kTxb || in.op == O::kTxl || (fetch && tt != TT::kRect)) lod_words = 1u;
        else if (in.op == O::kTxd) lod_words = 2u * nc;
        else if (array) lod_words = 1u; // per pixel LOD bias 0 with the address override
        const uint32_t nwords = nc + lod_words + (array ? 2u : 0u);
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
        Smp smp;
        smp.dst = temp(res), smp.data = temp(data);
        smp.image = shared(static_cast<uint16_t>(in.unit * kTexStateDwords + 4u));
        smp.sampler = fetch ? meta_reg(in.unit, kMetaFetchSampler) : shared(static_cast<uint16_t>(in.unit * kTexStateDwords));
        smp.dim = nc, smp.lod = lodm;
        smp.pplod = lodm == SmpLod::kBias || lodm == SmpLod::kReplace;
        smp.tao = array;
        smp.nncoords = fetch || tt == TT::kRect;
        if (!emit_u(ins, enc_smp(ins, smp), "texture temporary register out of range")) return false;
        const uint32_t pad = (8u - ((out.bytes + 4u) & 7u)) & 7u;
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
        if ((sm->target != gpu::shader::TexTarget::k2D &&
             sm->target != gpu::shader::TexTarget::kRect) ||
            sm->ret != gpu::shader::TexRet::kFloat) {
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
        const bool dst_out = in.dst.file == gpu::shader::File::kOutput && in.dst.index < num_targets;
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
        uint8_t res_base = alloc_temp();
        if (res_base == 0xffu) return false;
        for (uint32_t c = 1u; c < 4u; ++c) {
            const uint8_t t = alloc_temp();
            if (t == 0xffu) return false;
            if (t != res_base + c) {
                fail("temp allocation");
                return false;
            }
        }
        uint8_t ins[32]{};
        const uint32_t shared_base = sm->unit * 8u;
        const bool nncoords = sm->target == gpu::shader::TexTarget::kRect ||
                              in.target == gpu::shader::TexTarget::kRect;
        const uint32_t n = enc_smp2d(ins, temp(res_base), 0u, temp(coord_base),
                                     shared(shared_base + 4u), shared(shared_base),
                                     4u, true, nncoords);
        if (!n) {
            fail("texture temporary register out of range");
            return false;
        }
        if (!emit(ins, n)) return false;
        // Align the next instruction group to 8 bytes, folding pco-style
        // padding into the WDF group length.
        const uint32_t pad = (8u - ((out.bytes + 4u) & 7u)) & 7u;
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
            if (sat) {
                const uint8_t t = alloc_temp();
                if (t == 0xffu) return false;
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
            if (d.index >= num_targets) {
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
            result = temp(static_cast<uint16_t>(4u * d.index + comp));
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
                n = enc_mov(ins, temp(static_cast<uint16_t>(4u * d.index + comp)), result);
                if (!emit(ins, n)) return false;
            } else if (d.file == gpu::shader::File::kTemp) {
                uint8_t& slot = temp_map[d.index][comp];
                const uint8_t t = static_cast<uint8_t>(slot == 0xffu ? (slot = alloc_temp()) : slot);
                if (t == 0xffu) return false;
                if (slot != result.num || result.bank != 1u) {
                    n = enc_mov(ins, temp(slot), result);
                    if (!emit(ins, n)) return false;
                }
            }
        }
        if (d.file == gpu::shader::File::kOutput && d.index < num_targets && (d.mask & (1u << comp)))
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

    bool blend_factor(uint32_t factor, uint32_t c, uint8_t dst_base,
                      uint8_t one_t, uint8_t& out_t) {
        const uint8_t src_c = static_cast<uint8_t>(c);
        const uint8_t dst_c = static_cast<uint8_t>(dst_base + c);
        switch (factor) {
        case 0: out_t = zero_tmp; return true;                   // Zero
        case 1: out_t = one_t; return true;                      // One
        case 2: out_t = src_c; return true;                      // SrcColor
        case 3: return blend_one_minus(src_c, one_t, out_t);     // OneMinusSrcColor
        case 4: out_t = dst_c; return true;                      // DstColor
        case 5: return blend_one_minus(dst_c, one_t, out_t);     // OneMinusDstColor
        case 6: out_t = 3u; return true;                         // SrcAlpha
        case 7: return blend_one_minus(3u, one_t, out_t);        // OneMinusSrcAlpha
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
            const uint32_t n = enc_min(ins, temp(v), temp(3u), temp(inv_da));
            if (!emit(ins, n)) return false;
            out_t = v;
            return true;
        }
        default:
            fail("unsupported blend factor");
            return false;
        }
    }

    bool emit_blend() {
        if (!blend.active()) return true;
        // Keep the four destination registers as a 4-aligned temp group.
        const uint32_t base = (next_temp + 3u) & ~3u;
        if (base > 63u || base + 4u >= kMaxTempRegs) {
            fail("blend temp range");
            return false;
        }
        next_temp = base;
        for (uint32_t i = 0; i < 4u; ++i)
            if (alloc_temp() == 0xffu) return false;
        {
            uint8_t ins[16];
            const uint32_t n0 = enc_unpck_u8888(ins, temp(static_cast<uint16_t>(base)));
            if (!n0 || !emit(ins, n0)) {
                fail("blend unpack");
                return false;
            }
        }
        uint8_t one_t = 0xffu, zero_t = 0xffu;
        if (!const_temp(0x3f800000u, one_t) || !const_temp(0u, zero_t)) return false;
        zero_tmp = zero_t;
        const uint32_t src_rgb = blend.src_rgb, dst_rgb = blend.dst_rgb, eq_rgb = blend.eq_rgb;
        const uint32_t src_a = blend.src_a, dst_a = blend.dst_a, eq_a = blend.eq_a;
        for (uint32_t c = 0; c < 4u; ++c) {
            const uint32_t mask_bit = 1u << c;
            if (!(blend.color_mask & mask_bit)) {
                uint8_t ins[16];
                const uint32_t n = enc_mov(ins, temp(static_cast<uint16_t>(c)),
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
                    ? enc_min(ins, temp(result), temp(static_cast<uint16_t>(c)),
                              temp(static_cast<uint16_t>(base + c)))
                    : enc_max(ins, temp(result), temp(static_cast<uint16_t>(c)),
                              temp(static_cast<uint16_t>(base + c)));
                if (!emit(ins, n)) return false;
            } else {
                uint8_t sf = 0, df = 0;
                if (!blend_factor(sf_factor, c, static_cast<uint8_t>(base), one_t, sf) ||
                    !blend_factor(df_factor, c, static_cast<uint8_t>(base), one_t, df))
                    return false;
                if (eq == 0u) { // Add: dst*df + src*sf
                    const uint8_t ps = alloc_temp();
                    if (ps == 0xffu) return false;
                    uint32_t n = enc_mul(ins, temp(ps), temp(static_cast<uint16_t>(c)), temp(sf));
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
                    const uint32_t a = rev ? static_cast<uint32_t>(base + c) : c;
                    const uint32_t af = rev ? df : sf;
                    const uint32_t b = rev ? c : static_cast<uint32_t>(base + c);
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
            const uint32_t nm = enc_mov(ins, temp(static_cast<uint16_t>(c)), temp(result));
            if (!emit(ins, nm)) return false;
        }
        return true;
    }

    bool run() {
        if (ir.stage != gpu::shader::Stage::kFragment) {
            fail("not a fragment shader");
            return false;
        }
        if (ir.outputs.empty() || ir.outputs.size() > kMaxColorTargets) {
            fail("unsupported fragment output count");
            return false;
        }
        out.shared_units = 0u;
        for (const auto& sm : ir.samplers)
            if (sm.unit < kMaxTextureUnits && sm.unit + 1u > out.shared_units) out.shared_units = sm.unit + 1u;
        num_targets = 0;
        for (const auto& o : ir.outputs) {
            if (o.sem != gpu::shader::Sem::kColor || o.index >= kMaxColorTargets || o.mask != 0xfu) {
                fail("fragment output must be kColor0..3 vec4");
                return false;
            }
            if (o.index + 1u > num_targets) num_targets = o.index + 1u;
        }
        out.num_targets = num_targets;
        next_temp = 4u * num_targets;
        if (num_targets > 1u && blend.active()) {
            fail("MRT blending not supported");
            return false;
        }
        if (ir.inputs.size() > 4u) {
            fail("unsupported number of fragment inputs");
            return false;
        }
        out.input_count = static_cast<uint32_t>(ir.inputs.size());
        if (!ir.arrays.empty() || !ir.sbufs.empty() || ir.images.size() > 4u) {
            fail("unsupported shader resources");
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
                sm.ret != gpu::shader::TexRet::kFloat) {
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
        struct LoopFrame {
            uint32_t start_off = 0;
            uint32_t break_offs[8]{};
            uint32_t nbreaks = 0;
        };
        LoopFrame loop_stack[8]{};
        uint32_t loop_depth = 0u;
        uint32_t if_depth = 0u;

        auto emit_ialu_op = [&](IntOp iop, bool unary, const gpu::shader::Inst& ins) -> bool {
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, s1 = const_reg(kConstZero), dreg{};
                bool to_int = false;
                if (!resolve_src(ins.src[0], c, s0) || !to_temp(s0, s0)) return false;
                if (!unary && (!resolve_src(ins.src[1], c, s1) || !to_temp(s1, s1))) return false;
                if (!resolve_dst(ins.dst, c, false, dreg, to_int)) return false;
                uint8_t buf[16];
                if (!emit(buf, enc_ialu(buf, dreg, s0, s1, iop))) return false;
                if (!finish_dst(ins.dst, c, false, dreg, to_int)) return false;
            }
            return true;
        };

        // F2I / F2U round to zero (pck), I2F / U2F unpack (Mesa pco_trans_nir.c:3711-3734)
        auto emit_conv = [&](PckFmt fmt, bool to_float, const gpu::shader::Inst& ins) -> bool {
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, dreg{};
                bool to_int = false;
                if (!resolve_src(ins.src[0], c, s0) || !to_temp(s0, s0)) return false;
                if (!resolve_dst(ins.dst, c, ins.dst.sat && to_float, dreg, to_int)) return false;
                uint8_t buf[32];
                const uint32_t n = to_float ? enc_unpck(buf, dreg, s0, fmt, false) : enc_pck(buf, dreg, s0, fmt, true, false);
                if (!emit_u(buf, n, "conversion register")) return false;
                if (!finish_dst(ins.dst, c, ins.dst.sat && to_float, dreg, to_int)) return false;
            }
            return true;
        };

        auto emit_cmp_op = [&](CmpOp cop, const gpu::shader::Inst& ins) -> bool {
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, s1{}, dreg{};
                bool to_int = false;
                if (!resolve_src(ins.src[0], c, s0) || !to_temp(s0, s0)) return false;
                if (!resolve_src(ins.src[1], c, s1) || !to_temp(s1, s1)) return false;
                if (!resolve_dst(ins.dst, c, false, dreg, to_int)) return false;
                uint8_t buf[16];
                if (!emit(buf, enc_tst(buf, dreg, s0, s1, cop))) return false;
                if (!finish_dst(ins.dst, c, false, dreg, to_int)) return false;
            }
            return true;
        };

        for (uint32_t pc = 0; pc < ir.code.size(); ++pc) {
            const auto& ins = ir.code[pc];
            if (failed) break;
            switch (ins.op) {
            case gpu::shader::Op::kNop:
            case gpu::shader::Op::kRet:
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
            case gpu::shader::Op::kDdx:
            case gpu::shader::Op::kDdy:
                for (uint32_t c = 0; c < 4u; ++c) {
                    if (!(ins.dst.mask & (1u << c))) continue;
                    Reg s0{}, dreg{};
                    bool to_int = false;
                    if (!resolve_src(ins.src[0], c, s0) || !to_temp(s0, s0)) return false;
                    if (!resolve_dst(ins.dst, c, false, dreg, to_int)) return false;
                    uint8_t buf[16];
                    const uint32_t n = ins.op == gpu::shader::Op::kDdx
                                           ? enc_dsx(buf, dreg, s0)
                                           : enc_dsy(buf, dreg, s0);
                    if (!emit(buf, n)) return false;
                    if (!finish_dst(ins.dst, c, false, dreg, to_int)) return false;
                }
                break;
            case gpu::shader::Op::kSel:
                for (uint32_t c = 0; c < 4u; ++c) {
                    if (!(ins.dst.mask & (1u << c))) continue;
                    Reg sc{}, s1{}, s2{}, dreg{};
                    bool to_int = false;
                    if (!resolve_src(ins.src[0], c, sc) || !to_temp(sc, sc)) return false;
                    if (!resolve_src(ins.src[1], c, s1) || !to_temp(s1, s1)) return false;
                    if (!resolve_src(ins.src[2], c, s2) || !to_temp(s2, s2)) return false;
                    if (!resolve_dst(ins.dst, c, false, dreg, to_int)) return false;
                    uint8_t buf[16];
                    if (!emit(buf, enc_sel(buf, dreg, sc, s1, s2))) return false;
                    if (!finish_dst(ins.dst, c, false, dreg, to_int)) return false;
                }
                break;
            case gpu::shader::Op::kSlt: if (!emit_cmp_op(CmpOp::kFLt, ins)) return false; break;
            case gpu::shader::Op::kSle: if (!emit_cmp_op(CmpOp::kFLe, ins)) return false; break;
            case gpu::shader::Op::kSeq: if (!emit_cmp_op(CmpOp::kFEq, ins)) return false; break;
            case gpu::shader::Op::kSne: if (!emit_cmp_op(CmpOp::kFNe, ins)) return false; break;
            case gpu::shader::Op::kSge: if (!emit_cmp_op(CmpOp::kFGe, ins)) return false; break;
            case gpu::shader::Op::kSgt: if (!emit_cmp_op(CmpOp::kFGt, ins)) return false; break;
            case gpu::shader::Op::kILt: if (!emit_cmp_op(CmpOp::kILt, ins)) return false; break;
            case gpu::shader::Op::kIGe: if (!emit_cmp_op(CmpOp::kIGe, ins)) return false; break;
            case gpu::shader::Op::kIEq: if (!emit_cmp_op(CmpOp::kIEq, ins)) return false; break;
            case gpu::shader::Op::kINe: if (!emit_cmp_op(CmpOp::kINe, ins)) return false; break;
            case gpu::shader::Op::kULt: if (!emit_cmp_op(CmpOp::kULt, ins)) return false; break;
            case gpu::shader::Op::kUGe: if (!emit_cmp_op(CmpOp::kUGe, ins)) return false; break;
            case gpu::shader::Op::kIAdd: if (!emit_ialu_op(IntOp::kIAdd, false, ins)) return false; break;
            case gpu::shader::Op::kISub: if (!emit_ialu_op(IntOp::kISub, false, ins)) return false; break;
            case gpu::shader::Op::kIMul: if (!emit_ialu_op(IntOp::kIMul, false, ins)) return false; break;
            case gpu::shader::Op::kIMin: if (!emit_ialu_op(IntOp::kIMin, false, ins)) return false; break;
            case gpu::shader::Op::kIMax: if (!emit_ialu_op(IntOp::kIMax, false, ins)) return false; break;
            case gpu::shader::Op::kUMin: if (!emit_ialu_op(IntOp::kUMin, false, ins)) return false; break;
            case gpu::shader::Op::kUMax: if (!emit_ialu_op(IntOp::kUMax, false, ins)) return false; break;
            case gpu::shader::Op::kAnd:  if (!emit_ialu_op(IntOp::kAnd,  false, ins)) return false; break;
            case gpu::shader::Op::kOr:   if (!emit_ialu_op(IntOp::kOr,   false, ins)) return false; break;
            case gpu::shader::Op::kXor:  if (!emit_ialu_op(IntOp::kXor,  false, ins)) return false; break;
            case gpu::shader::Op::kShl:  if (!emit_ialu_op(IntOp::kShl,  false, ins)) return false; break;
            case gpu::shader::Op::kIShr: if (!emit_ialu_op(IntOp::kIShr, false, ins)) return false; break;
            case gpu::shader::Op::kUShr: if (!emit_ialu_op(IntOp::kUShr, false, ins)) return false; break;
            case gpu::shader::Op::kNot:  if (!emit_ialu_op(IntOp::kNot,  true,  ins)) return false; break;
            case gpu::shader::Op::kINeg: if (!emit_ialu_op(IntOp::kINeg, true,  ins)) return false; break;
            case gpu::shader::Op::kIAbs: if (!emit_ialu_op(IntOp::kIAbs, true,  ins)) return false; break;
            case gpu::shader::Op::kF2I:  if (!emit_conv(PckFmt::kS32, false, ins)) return false; break;
            case gpu::shader::Op::kF2U:  if (!emit_conv(PckFmt::kU32, false, ins)) return false; break;
            case gpu::shader::Op::kI2F:  if (!emit_conv(PckFmt::kS32, true, ins)) return false; break;
            case gpu::shader::Op::kU2F:  if (!emit_conv(PckFmt::kU32, true, ins)) return false; break;
            case gpu::shader::Op::kIf: {
                out.uses_control_flow = true;
                in_control_flow = true;
                Reg cond{};
                if (!resolve_src(ins.src[0], 0u, cond) || !to_temp(cond, cond)) return false;
                uint8_t buf[16];
                if (!emit(buf, enc_cndst(buf, cond))) return false;
                ++if_depth;
                break;
            }
            case gpu::shader::Op::kElse: {
                if (if_depth == 0u) { fail("unmatched else"); return false; }
                uint8_t buf[16];
                if (!emit(buf, enc_cndef(buf))) return false;
                break;
            }
            case gpu::shader::Op::kEndIf: {
                if (if_depth == 0u) { fail("unmatched endif"); return false; }
                uint8_t buf[16];
                if (!emit(buf, enc_cndend(buf))) return false;
                --if_depth;
                if (if_depth == 0u && loop_depth == 0u) in_control_flow = false;
                break;
            }
            case gpu::shader::Op::kLoop: {
                out.uses_control_flow = true;
                in_control_flow = true;
                if (loop_depth >= 8u) { fail("loop nesting too deep"); return false; }
                loop_stack[loop_depth++] = {out.bytes, {}, 0u};
                break;
            }
            case gpu::shader::Op::kBreak: {
                if (loop_depth == 0u) { fail("break outside loop"); return false; }
                auto& lf = loop_stack[loop_depth - 1u];
                if (lf.nbreaks >= 8u) { fail("too many breaks in loop"); return false; }
                lf.break_offs[lf.nbreaks++] = out.bytes;
                uint8_t buf[16];
                if (!emit(buf, enc_br(buf, 0))) return false;
                break;
            }
            case gpu::shader::Op::kCont: {
                if (loop_depth == 0u) { fail("continue outside loop"); return false; }
                const int32_t rel = static_cast<int32_t>(loop_stack[loop_depth - 1u].start_off) -
                                    static_cast<int32_t>(out.bytes);
                uint8_t buf[16];
                if (!emit(buf, enc_br(buf, rel))) return false;
                break;
            }
            case gpu::shader::Op::kEndLoop: {
                if (loop_depth == 0u) { fail("unmatched endloop"); return false; }
                const auto lf = loop_stack[--loop_depth];
                const int32_t back_rel = static_cast<int32_t>(lf.start_off) -
                                         static_cast<int32_t>(out.bytes);
                uint8_t buf[16];
                if (!emit(buf, enc_br(buf, back_rel))) return false;
                for (uint32_t bi = 0; bi < lf.nbreaks; ++bi) {
                    const uint32_t boff = lf.break_offs[bi];
                    const int32_t fwd_rel = static_cast<int32_t>(out.bytes) -
                                            static_cast<int32_t>(boff);
                    enc_br(out.code + boff, fwd_rel);
                }
                break;
            }
            case gpu::shader::Op::kLdImg: {
                const uint32_t unit = ins.unit;
                if (unit >= 4u) { fail("storage image unit out of range"); return false; }
                out.image_mask |= (1u << unit);
                const uint8_t res_base = alloc_temp_contiguous(4u);
                if (res_base == 0xffu) return false;
                uint8_t buf[16];
                if (!emit(buf, enc_ld(buf, 0u, temp(res_base),
                                      shared(static_cast<uint16_t>(64u + unit * 2u)), 4u))) return false;
                if (!emit(buf, enc_wdf(buf, 0u))) return false;
                for (uint32_t c = 0; c < 4u; ++c) {
                    if (!(ins.dst.mask & (1u << c))) continue;
                    Reg dreg{};
                    bool to_int = false;
                    if (!resolve_dst(ins.dst, c, false, dreg, to_int)) return false;
                    if (!emit(buf, enc_mov(buf, dreg, temp(static_cast<uint16_t>(res_base + c))))) return false;
                    if (!finish_dst(ins.dst, c, false, dreg, to_int)) return false;
                }
                break;
            }
            case gpu::shader::Op::kStImg: {
                const uint32_t unit = ins.unit;
                if (unit >= 4u) { fail("storage image unit out of range"); return false; }
                out.image_mask |= (1u << unit);
                const uint8_t src_base = alloc_temp_contiguous(4u);
                if (src_base == 0xffu) return false;
                uint8_t buf[16];
                for (uint32_t c = 0; c < 4u; ++c) {
                    Reg v{};
                    if (!resolve_src(ins.src[1], c, v)) return false;
                    if (!emit(buf, enc_mov(buf, temp(static_cast<uint16_t>(src_base + c)), v))) return false;
                }
                if (!emit(buf, enc_st(buf, 0u, temp(src_base),
                                      shared(static_cast<uint16_t>(64u + unit * 2u)), 4u))) return false;
                if (!emit(buf, enc_wdf(buf, 0u))) return false;
                break;
            }
            case gpu::shader::Op::kMemBar: {
                uint8_t buf[16];
                if (!emit(buf, enc_barrier(buf))) return false;
                break;
            }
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
            case gpu::shader::Op::kCeil: {
                gpu::shader::Src neg_src = ins.src[0];
                neg_src.neg = !neg_src.neg;
                if (!emit_sngl_unary(gpu::shader::Op::kFloor, ins.dst, neg_src)) return false;
                if (!const_temp(0x3f800000u, one_tmp) || !const_temp(0u, zero_tmp)) return false;
                for (uint32_t c = 0; c < 4u; ++c) {
                    if (!(ins.dst.mask & (1u << c))) continue;
                    Reg dreg{};
                    bool to_int = false;
                    if (!resolve_dst(ins.dst, c, false, dreg, to_int)) return false;
                    uint8_t buf[16];
                    const uint32_t n = enc_fma(buf, dreg, dreg, temp(one_tmp), temp(zero_tmp),
                                               ins.dst.sat, true, false);
                    if (!emit(buf, n)) return false;
                }
                break;
            }
            case gpu::shader::Op::kKill: {
                out.uses_discard = true;
                uint8_t buf[16];
                if (ins.src[0].file == gpu::shader::File::kNone) {
                    const uint32_t n = enc_atst(buf, 0u, const_reg(kConstZero), const_reg(kConstZero), 0u);
                    if (!emit(buf, n)) return false;
                } else {
                    Reg cond{};
                    if (!resolve_src(ins.src[0], 0u, cond) || !to_temp(cond, cond)) return false;
                    const uint32_t n = enc_atst(buf, 0u, cond, const_reg(kConstZero), 2u);
                    if (!emit(buf, n)) return false;
                }
                if (!emit(buf, enc_wdf(buf, 0u))) return false;
                if (!emit(buf, enc_depthf(buf))) return false;
                break;
            }
            default:
                fail("unsupported shader op");
                return false;
            }
            reclaim_dead_temps(pc);
        }
        if (failed) return false;
        out.target_mask = 0u;
        for (uint32_t t = 0; t < num_targets; ++t) {
            if (out_written[t] != 0xfu) {
                fail("fragment output components not all written");
                return false;
            }
            out.target_mask |= 1u << t;
        }
        if (!emit_blend()) return false;
        const uint8_t pack_t = alloc_temp();
        if (pack_t == 0xffu) return false;
        uint8_t ins[16];
        for (uint32_t t = 0; t < num_targets; ++t) {
            uint32_t n = enc_pack_u8888(ins, temp(pack_t), temp(static_cast<uint16_t>(4u * t)));
            if (!emit(ins, n)) return false;
            n = enc_mov(ins, pixout(static_cast<uint16_t>(t)), temp(pack_t), t + 1u == num_targets);
            if (!emit(ins, n)) return false;
        }
        uint32_t n = enc_end_frag(ins);
        if (!emit(ins, n)) return false;
        // Pad to a 16-byte boundary with 0xff.
        while (out.bytes & 15u) {
            if (out.bytes >= FragProgram::kMaxBytes) {
                fail("fragment code too large");
                return false;
            }
            out.code[out.bytes++] = 0xffu;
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
        if (!n || out.bytes + n > VertProgram::kMaxBytes) {
            out.why = "vertex code too large";
            return false;
        }
        for (uint32_t i = 0; i < n; ++i) out.code[out.bytes + i] = bytes[i];
        out.bytes += n;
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

    auto resolve_dst = [&](const gpu::shader::Dst& d, uint32_t c, Reg& r) -> bool {
        if (d.file == gpu::shader::File::kOutput) {
            if (d.index >= ir.outputs.size()) { out.why = "vertex output out of range"; return false; }
            r = temp(static_cast<uint16_t>(d.index * 4u + c));
            return true;
        }
        if (d.file == gpu::shader::File::kTemp) {
            const uint8_t t = get_temp(d.index, c);
            if (t == 0xffu) return false;
            r = temp(t);
            return true;
        }
        out.why = "unsupported vertex dst";
        return false;
    };

    auto resolve_src = [&](const gpu::shader::Src& s, uint32_t c, Reg& r) -> bool {
        const uint32_t lane = gpu::shader::swz_comp(s.swizzle, static_cast<uint8_t>(c));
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

    for (const auto& ins : ir.code) {
        uint8_t buf[16]{};
        switch (ins.op) {
        case gpu::shader::Op::kNop:
        case gpu::shader::Op::kRet:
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
            if (!resolve_src(ins.src[0], 0u, cond)) return false;
            if (!emit(buf, enc_cndst(buf, cond))) return false;
            break;
        }
        case gpu::shader::Op::kElse:
            if (!emit(buf, enc_cndef(buf))) return false;
            break;
        case gpu::shader::Op::kEndIf:
            if (!emit(buf, enc_cndend(buf))) return false;
            break;
        default:
            out.why = "unsupported vertex op";
            return false;
        }
    }

    uint8_t end_ins[16]{};
    if (!emit(end_ins, enc_end_vert(end_ins))) return false;
    while (out.bytes & 15u) {
        if (out.bytes >= VertProgram::kMaxBytes) { out.why = "vertex code too large"; return false; }
        out.code[out.bytes++] = 0xffu;
    }
    out.temps = next_temp;
    return true;
}

bool compile_fragment(const gpu::shader::Module& ir, FragProgram& out, bool perspective,
                      const FragBlend& blend, const FragConsts* consts) {
    out = {};
    out.perspective = perspective;
    Compiler c{ir, out, blend, consts};
    c.init();
    return c.run();
}

bool compile_compute(const gpu::shader::Module& ir, ComputeProgram& out) {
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
    if (out.local_size[0] * out.local_size[1] * out.local_size[2] > 512u) {
        out.why = "workgroup invocations exceed 512";
        return false;
    }

    auto emit = [&](const uint8_t* bytes, uint32_t n) -> bool {
        if (!n || out.bytes + n > ComputeProgram::kMaxBytes) {
            out.why = "compute code too large";
            return false;
        }
        for (uint32_t i = 0; i < n; ++i) out.code[out.bytes + i] = bytes[i];
        out.bytes += n;
        return true;
    };

    uint32_t next_temp = 4u;
    uint8_t tmap[kMaxIrTemps][4]{};
    for (uint32_t i = 0; i < kMaxIrTemps; ++i)
        for (uint32_t c = 0; c < 4u; ++c) tmap[i][c] = 0xffu;

    auto alloc_t = [&]() -> uint8_t {
        if (next_temp >= kMaxTempRegs) {
            out.why = "too many compute temps";
            return 0xffu;
        }
        return static_cast<uint8_t>(next_temp++);
    };

    auto get_temp = [&](uint32_t idx, uint32_t comp) -> uint8_t {
        if (idx >= kMaxIrTemps || comp >= 4u) return 0xffu;
        if (tmap[idx][comp] == 0xffu) tmap[idx][comp] = alloc_t();
        return tmap[idx][comp];
    };

    auto resolve_src = [&](const gpu::shader::Src& s, uint32_t comp, Reg& r) -> bool {
        const uint32_t lane = gpu::shader::swz_comp(s.swizzle, static_cast<uint8_t>(comp));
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
            if (bits == 0u) { r = const_reg(kConstZero); return true; }
            if (bits == 0x3f800000u) { r = const_reg(kConstOne); return true; }
            const uint8_t t = alloc_t();
            if (t == 0xffu) return false;
            uint8_t ins[16];
            if (!emit(ins, enc_mov_imm(ins, temp(t), bits))) return false;
            r = temp(t);
            return true;
        }
        if (s.file == gpu::shader::File::kInput) {
            r = temp(static_cast<uint16_t>(lane < 3u ? lane : 0u));
            return true;
        }
        out.why = "unsupported compute source";
        return false;
    };

    // Shared DRC wait tracking (allows back-to-back loads to overlap in flight)
    // and dead workgroup barrier elimination when no memory op follows.
    bool pending_drc0 = false;
    uint64_t pending_temp_mask = 0u;
    auto flush_drc0 = [&]() -> bool {
        if (!pending_drc0) return true;
        uint8_t wbuf[8]{};
        if (!emit(wbuf, enc_wdf(wbuf, 0u))) return false;
        pending_drc0 = false;
        pending_temp_mask = 0u;
        return true;
    };
    auto has_later_mem_op = [&](size_t from_pc) -> bool {
        for (size_t q = from_pc + 1u; q < ir.code.size(); ++q) {
            switch (ir.code[q].op) {
            case gpu::shader::Op::kLdG:
            case gpu::shader::Op::kStG:
            case gpu::shader::Op::kLdS:
            case gpu::shader::Op::kStS:
            case gpu::shader::Op::kLdImg:
            case gpu::shader::Op::kStImg:
            case gpu::shader::Op::kAtomG:
            case gpu::shader::Op::kAtomS:
            case gpu::shader::Op::kAtomImg:
                return true;
            default:
                break;
            }
        }
        return false;
    };

    for (size_t pc = 0; pc < ir.code.size(); ++pc) {
        const auto& ins = ir.code[pc];
        // Wait on pending DRC0 loads before reading any temp they target.
        if (pending_drc0) {
            for (uint32_t s = 0; s < 3u; ++s) {
                if (ins.src[s].file == gpu::shader::File::kTemp &&
                    ins.src[s].index < 64u &&
                    ((pending_temp_mask >> ins.src[s].index) & 1u)) {
                    if (!flush_drc0()) return false;
                    break;
                }
            }
        }
        uint8_t buf[16]{};
        switch (ins.op) {
        case gpu::shader::Op::kNop:
        case gpu::shader::Op::kRet:
            break;
        case gpu::shader::Op::kMov:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s{};
                if (!resolve_src(ins.src[0], c, s)) return false;
                const uint8_t d = get_temp(ins.dst.index, c);
                if (d == 0xffu || !emit(buf, enc_mov(buf, temp(d), s))) return false;
            }
            break;
        case gpu::shader::Op::kAdd:
        case gpu::shader::Op::kMul:
        case gpu::shader::Op::kMin:
        case gpu::shader::Op::kMax:
        case gpu::shader::Op::kMad:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, s1{}, s2{};
                if (!resolve_src(ins.src[0], c, s0) || !resolve_src(ins.src[1], c, s1)) return false;
                if (ins.op == gpu::shader::Op::kMad && !resolve_src(ins.src[2], c, s2)) return false;
                const uint8_t d = get_temp(ins.dst.index, c);
                if (d == 0xffu) return false;
                uint32_t n = 0;
                if (ins.op == gpu::shader::Op::kMul) n = enc_mul(buf, temp(d), s0, s1, ins.dst.sat);
                else if (ins.op == gpu::shader::Op::kAdd) n = enc_fma(buf, temp(d), s0, const_reg(kConstOne), s1, ins.dst.sat);
                else if (ins.op == gpu::shader::Op::kMad) n = enc_fma(buf, temp(d), s0, s1, s2, ins.dst.sat);
                else if (ins.op == gpu::shader::Op::kMin) n = enc_min(buf, temp(d), s0, s1);
                else n = enc_max(buf, temp(d), s0, s1);
                if (!emit(buf, n)) return false;
            }
            break;
        case gpu::shader::Op::kRcp:
        case gpu::shader::Op::kRsq:
        case gpu::shader::Op::kLog2:
        case gpu::shader::Op::kExp2:
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{};
                if (!resolve_src(ins.src[0], c, s0)) return false;
                const uint8_t d = get_temp(ins.dst.index, c);
                if (d == 0xffu) return false;
                const SnglOp sop = ins.op == gpu::shader::Op::kRcp ? SnglOp::kRcp
                                 : ins.op == gpu::shader::Op::kRsq ? SnglOp::kRsq
                                 : ins.op == gpu::shader::Op::kLog2 ? SnglOp::kLog2
                                 : SnglOp::kExp2;
                if (!emit(buf, enc_sngl(buf, temp(d), s0, sop))) return false;
            }
            break;
        case gpu::shader::Op::kLdG: {
            const uint32_t unit = ins.unit;
            if (unit >= 8u) { out.why = "compute sbuf unit out of range"; return false; }
            out.sbuf_mask |= 1u << unit;
            if (out.shared_dwords < (unit + 1u) * 2u) out.shared_dwords = (unit + 1u) * 2u;
            const uint8_t d0 = get_temp(ins.dst.index, 0u);
            if (d0 == 0xffu) return false;
            if (!emit(buf, enc_ld(buf, 0u, temp(d0), shared(static_cast<uint16_t>(unit * 2u)), 1u))) return false;
            pending_drc0 = true;
            if (ins.dst.index < 64u) pending_temp_mask |= (uint64_t{1} << ins.dst.index);
            break;
        }
        case gpu::shader::Op::kStG: {
            if (!flush_drc0()) return false;
            const uint32_t unit = ins.unit;
            if (unit >= 8u) { out.why = "compute sbuf unit out of range"; return false; }
            out.sbuf_mask |= 1u << unit;
            if (out.shared_dwords < (unit + 1u) * 2u) out.shared_dwords = (unit + 1u) * 2u;
            Reg val{};
            if (!resolve_src(ins.src[1], 0u, val)) return false;
            if (!emit(buf, enc_st(buf, 0u, val, shared(static_cast<uint16_t>(unit * 2u)), 1u))) return false;
            pending_drc0 = true;
            break;
        }
        case gpu::shader::Op::kLdImg: {
            const uint32_t unit = ins.unit;
            if (unit >= 4u) { out.why = "compute image unit out of range"; return false; }
            out.image_mask |= 1u << unit;
            if (out.shared_dwords < 16u + (unit + 1u) * 2u) out.shared_dwords = 16u + (unit + 1u) * 2u;
            const uint8_t d0 = get_temp(ins.dst.index, 0u);
            if (d0 == 0xffu) return false;
            if (!emit(buf, enc_ld(buf, 0u, temp(d0), shared(static_cast<uint16_t>(16u + unit * 2u)), 1u))) return false;
            pending_drc0 = true;
            if (ins.dst.index < 64u) pending_temp_mask |= (uint64_t{1} << ins.dst.index);
            break;
        }
        case gpu::shader::Op::kStImg: {
            if (!flush_drc0()) return false;
            const uint32_t unit = ins.unit;
            if (unit >= 4u) { out.why = "compute image unit out of range"; return false; }
            out.image_mask |= 1u << unit;
            if (out.shared_dwords < 16u + (unit + 1u) * 2u) out.shared_dwords = 16u + (unit + 1u) * 2u;
            Reg val{};
            if (!resolve_src(ins.src[1], 0u, val)) return false;
            if (!emit(buf, enc_st(buf, 0u, val, shared(static_cast<uint16_t>(16u + unit * 2u)), 1u))) return false;
            pending_drc0 = true;
            break;
        }
        case gpu::shader::Op::kIAdd:
        case gpu::shader::Op::kISub:
        case gpu::shader::Op::kIMul:
        case gpu::shader::Op::kAnd:
        case gpu::shader::Op::kOr:
        case gpu::shader::Op::kXor:
        case gpu::shader::Op::kShl:
        case gpu::shader::Op::kIShr:
        case gpu::shader::Op::kUShr: {
            const IntOp iop = ins.op == gpu::shader::Op::kIAdd ? IntOp::kIAdd
                            : ins.op == gpu::shader::Op::kISub ? IntOp::kISub
                            : ins.op == gpu::shader::Op::kIMul ? IntOp::kIMul
                            : ins.op == gpu::shader::Op::kAnd  ? IntOp::kAnd
                            : ins.op == gpu::shader::Op::kOr   ? IntOp::kOr
                            : ins.op == gpu::shader::Op::kXor  ? IntOp::kXor
                            : ins.op == gpu::shader::Op::kShl  ? IntOp::kShl
                            : ins.op == gpu::shader::Op::kIShr ? IntOp::kIShr
                            : IntOp::kUShr;
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!(ins.dst.mask & (1u << c))) continue;
                Reg s0{}, s1{};
                if (!resolve_src(ins.src[0], c, s0) || !resolve_src(ins.src[1], c, s1)) return false;
                const uint8_t d = get_temp(ins.dst.index, c);
                if (d == 0xffu || !emit(buf, enc_ialu(buf, temp(d), s0, s1, iop))) return false;
            }
            break;
        }
        case gpu::shader::Op::kIf: {
            out.uses_control_flow = true;
            Reg cond{};
            if (!resolve_src(ins.src[0], 0u, cond)) return false;
            if (!emit(buf, enc_cndst(buf, cond))) return false;
            break;
        }
        case gpu::shader::Op::kElse:
            if (!emit(buf, enc_cndef(buf))) return false;
            break;
        case gpu::shader::Op::kEndIf:
            if (!emit(buf, enc_cndend(buf))) return false;
            break;
        case gpu::shader::Op::kBarrier:
        case gpu::shader::Op::kMemBar:
            if (!flush_drc0()) return false;
            if (has_later_mem_op(pc)) {
                out.uses_barrier = true;
                if (!emit(buf, enc_barrier(buf))) return false;
            }
            break;
        default:
            out.why = "unsupported compute op";
            return false;
        }
    }

    if (!flush_drc0()) return false;
    uint8_t end_ins[16]{};
    if (!emit(end_ins, enc_end_compute(end_ins))) return false;
    while (out.bytes & 15u) {
        if (out.bytes >= ComputeProgram::kMaxBytes) { out.why = "compute code too large"; return false; }
        out.code[out.bytes++] = 0xffu;
    }
    out.temps = next_temp;
    return true;
}

} // namespace pvr::rogue::usc
