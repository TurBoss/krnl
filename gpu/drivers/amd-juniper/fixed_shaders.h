// Evergreen VLIW5 fixed-function transform, smooth colour and texture stages.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "raster_shaders.h"
#include "fixed_light.h"

namespace fb::juniper {

// The caller bounds units to 0..2, supplies a nonempty 48- or 64-byte-stride VB and
// reserves 4 KiB on a 256-byte boundary. Bind each sampler and texture at its
// own unit. The viewport and clipper consume homogeneous clip coordinates.
template<class Cmd>
inline void fixed_shaders(Cmd& c, volatile uint32_t* cpu, uint64_t gpu, uint64_t vb_mc,
                          uint32_t vertex_count, const float* mvp, unsigned units, const gpu::pipe::Fixed& ff) {
    constexpr uint32_t barrier = 1u << 31, end = 1u << 21, done = 0x54u << 22;
    constexpr uint32_t xyzw = (1u << 3) | (2u << 6) | (3u << 9);
    constexpr uint32_t float4 = (xyzw << 9) | (35u << 22) | (2u << 28) | (1u << 30);
    constexpr uint32_t alu = barrier | (8u << 26);
    auto put = [](volatile uint32_t* p, uint32_t a, uint32_t b) {
        p[0] = abi::cpu_to_le32(a);
        p[1] = abi::cpu_to_le32(b);
    };

    // VS qwords 0..5: VC, ALU, position export and up to two parameters.
    // R0.x indexes the vertex. R1 holds position, R2 colour, R3 packed UVs.
    const unsigned uv = units ? 1 : 0;
    const bool lit = ff.light_flags & abi::kPipeLtEnable;
    const unsigned stride = lit ? 64 : 48;
    const unsigned fetch = lit ? 4 : 2 + uv;
    const unsigned vc = lit ? 80 : 24;
    unsigned ops = 16;
    if (lit) {
        fixed_light_constants(cpu + 512, ff);
        ops += fixed_light_shader(cpu + 44, ff.light_flags & abi::kPipeLtNormalize);
    }
    put(cpu, vc, barrier | (2u << 22) | ((fetch - 1) << 10));
    put(cpu + 2, (1u << 30) | 6, alu | ((ops - 1) << 18)); // lock KC0
    put(cpu + 4, 60 | (1u << 13) | (5u << 15), barrier | done | xyzw);
    for (unsigned i = 0; i <= uv; ++i) {
        const uint32_t exp = i == uv ? done | end : 0x53u << 22;
        put(cpu + 6 + i * 2, i | (2u << 13) | ((2 + i) << 15), exp | xyzw);
    }
    // Four DOT4 groups, each writing a single component of R5. Transpose
    // the column-major MVP into four contiguous row constants for KC0.
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t bits;
            __builtin_memcpy(&bits, mvp + 4 * i + row, sizeof(bits));
            cpu[512 + row * 4 + i] = abi::cpu_to_le32(bits);
            const uint32_t src = 1 | (i << 10) | ((128 + row) << 13) | (i << 23);
            const uint32_t dst = (row == i ? 1u << 4 : 0) | (0xbeu << 7) | (5u << 21) | (i << 29);
            put(cpu + 12 + row * 8 + i * 2, src | (i == 3 ? barrier : 0), dst);
        }
    }
    // Use independent 16-byte VC reads for lit vertices. A single 64-byte
    // mega-fetch returned inconsistent normals at offset 48 on Juniper XT.
    for (unsigned i = 0; i < fetch; ++i) {
        const unsigned bytes = !lit && i == 0 ? fetch * 16 : 16;
        put(cpu + 2 * vc + 4 * i, (bytes - 1) << 26, float4 | (1 + i));
        put(cpu + 2 * vc + 2 + 4 * i, ((lit || i == 0) ? 1u << 19 : 0u) | (i * 16), 0);
    }

    // PS qwords 0..3 contain control flow. Preserve the barycentrics in
    // R0.xy until all UVs are in R7/R8, then interpolate RGBA into R0.
    volatile uint32_t* ps = cpu + 256;
    const unsigned interp_count = 8 + 4 * units;
    put(ps, 4, alu | ((interp_count - 1) << 18));
    for (unsigned u = 0; u < units; ++u)
        interpolate_pair(ps + 8 + 8 * u, u != 0, 1, u + 7);
    interpolate_pair(ps + 8 + 8 * units, true, 0, 0);
    interpolate_pair(ps + 16 + 8 * units, false, 0, 0);

    unsigned cf = 2;
    if (units) {
        // Each sample reads normalized coordinates and writes its own result
        // register. Both fetches are independent and share a TC clause.
        constexpr unsigned tc = 88;
        put(ps + cf, tc, barrier | (1u << 22) | ((units - 1) << 10));
        cf += 2;
        for (unsigned u = 0; u < units; ++u) {
            volatile uint32_t* t = ps + 2 * tc + 4 * u;
            put(t, 0x10 | (u << 8) | ((u + 7) << 16), (u + 1) | (xyzw << 9) | (0xfu << 28));
            put(t + 2, (u << 15) | ((u * 2) << 20) | ((1 + u * 2) << 23) | (4u << 26) | (5u << 29), 0);
        }
    }
    // Preserve primary colour in R0 and sampled texels in R1/R2. Stage
    // results go to R3. R4..6 hold each argument after swizzle/inversion.
    // At most 3 * (4 instructions + 2 literal pairs) and 12 arithmetic
    // instructions per stage fit between qword 20 and the samples at 88.
    unsigned slots = 0;
    auto emit = [&](uint32_t a, uint32_t b) { put(ps + 40 + 2 * slots++, a, b); };
    for (unsigned u = 0; u < units; ++u) {
        const auto& e = ff.unit[u].env;
        using Op = abi::PipeEnvOp;
        using Src = abi::PipeEnvSrc;
        auto op = [&](unsigned i) { return Op(i == 3 ? e.op_a : e.op_rgb); };
        auto arity = [](Op o) { return o == Op::kReplace ? 1u : o == Op::kInterpolate ? 3u : 2u; };
        auto arithmetic = [&](unsigned i, unsigned dst, unsigned a, unsigned b, bool mul,
                              bool negate, unsigned scale = 0, bool clamp = false) {
            const uint32_t src = a | (i << 10) | (b << 13) | (i << 23) | (uint32_t(negate) << 25);
            const uint32_t out = (1u << 4) | (scale << 5) | (uint32_t(mul) << 7) |
                                 (dst << 21) | (i << 29) | (uint32_t(clamp) << 31);
            emit(src | (i == 3 ? barrier : 0), out);
        };
        for (unsigned j = 0; j < 3; ++j) {
            if (j >= arity(op(0)) && j >= arity(op(3))) break;
            bool literal = false;
            for (unsigned i = 0; i < 4; ++i) {
                const bool used = j < arity(op(i));
                const Src s = used ? Src((i == 3 ? e.src_a : e.src_rgb)[j]) : Src::kPrimary;
                const unsigned arg = used ? (i == 3 ? e.operand_a : e.operand_rgb)[j] : 0;
                unsigned reg = 0;
                if (s == Src::kTexture) reg = u + 1;
                else if (s == Src::kConstant) reg = 0xfd, literal = true;
                else if (s == Src::kPrevious) reg = u ? 3 : 0;
                else if (s != Src::kPrimary) reg = 1 + unsigned(s) - unsigned(Src::kTexture0);
                const unsigned channel = arg & 2 ? 3 : i;
                const bool invert = arg & 1;
                emit((invert ? 0xf9u : 0xf8u) | (reg << 13) | (channel << 23) |
                     (uint32_t(invert) << 25) | (i == 3 ? barrier : 0),
                     (1u << 4) | ((4 + j) << 21) | (i << 29));
            }
            if (literal) {
                for (unsigned k = 0; k < 4; k += 2)
                    emit(__builtin_bit_cast(uint32_t, e.constant[k]), __builtin_bit_cast(uint32_t, e.constant[k+1]));
            }
        }
        // Interpolate = (a - b) * c + b. Signed add subtracts 0.5.
        for (unsigned i = 0; i < 4; ++i) {
            const Op o = op(i);
            arithmetic(i, 4, 4, o == Op::kReplace ? 0xf8 : 5, o == Op::kModulate,
                       o == Op::kSubtract || o == Op::kInterpolate);
        }
        if (op(0) == Op::kInterpolate || op(3) == Op::kInterpolate) {
            for (unsigned i = 0; i < 4; ++i)
                arithmetic(i, 4, 4, op(i) == Op::kInterpolate ? 6 : 0xf9, true, false);
        }
        for (unsigned i = 0; i < 4; ++i) {
            const Op o = op(i);
            arithmetic(i, 3, 4, o == Op::kInterpolate ? 5 : o == Op::kAddSigned ? 0xfc : 0xf8,
                       false, o == Op::kAddSigned, i == 3 ? e.shift_a : e.shift_rgb, true);
        }
    }
    if (units) {
        put(ps + cf, 20, alu | ((slots - 1) << 18));
        cf += 2;
    }
    put(ps + cf, (1u << 30) | (units ? 3u << 15 : 0), barrier | done | end | xyzw);

    c.set(0x2885c, uint32_t(gpu >> 8));
    c.set(0x28860, lit ? 8 : 6);
    c.set(0x28864, 0);
    c.set(0x28180, 1);
    c.set(0x28980, uint32_t((gpu + 2048) >> 8));
    c.set(0x28840, uint32_t((gpu + 1024) >> 8));
    c.set(0x28844, units ? 9 : 1);
    c.set(0x28848, 0);
    c.set(0x2884c, 2);
    c.set(0x2861c, 0x020100); // semantics 0, 1, 2
    for (unsigned i = 0; i <= uv; ++i) c.set(0x28644 + i * 4, 0x100 | i);
    c.set(0x286c4, uv << 1);
    c.set(0x286cc, (1u << 28) | (uv + 1));
    c.set(0x286d0, 0);
    c.set(0x286d4, 0);
    c.set(0x286d8, 0);
    c.set(0x286dc, 0);
    c.set(0x286e0, 1);
    c.set(0x286e4, 0);
    const uint32_t resource[] = {
        uint32_t(vb_mc), vertex_count * stride - 1, uint32_t(vb_mc >> 32) | (stride << 8),
        xyzw << 3, 0, 0, 0, 3u << 30,
    };
    c.resource(176, resource);
}

} // namespace fb::juniper
