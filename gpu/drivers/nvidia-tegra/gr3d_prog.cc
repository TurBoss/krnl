// NVIDIA Tegra20/30 GR3D program upload: vertex and fragment programs, their constants, the linker
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Upload sequences, register values and the linker encoding as the grate driver's documentation and the Ouya
// handover describe them (grate_program.c, grate_state.c emit_fs_program / emit_fp_program_dma / emit_linker)

#include "drivers/nvidia-tegra/gr3d_prog.h"
#include "abi/endian.h"
#include "drivers/nvidia-tegra/gr3d_regs.h"

namespace fb::tegra::gr3d {

namespace P = gpu::pipe;
namespace S = gpu::shader;

namespace {

constexpr uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }
constexpr uint32_t kPointCoordSource = 0x22b7; // linker source of the point sprite coordinate s, t, 0, 1

// Sequencer schedule word with its instruction address rebased: address << 2 | count
uint32_t rebase(uint32_t sched, uint32_t base) { return sched & 3u ? ((sched >> 2) - base) << 2 | (sched & 3u) : 0u; }

void sched_range(const gpu::Vec<uint32_t>& sched, uint32_t e0, uint32_t e1, uint32_t& lo, uint32_t& hi) {
    lo = ~0u, hi = 0;
    for (uint32_t e = e0; e < e1 && e < sched.size(); ++e) {
        const uint32_t s = sched[e];
        if (!(s & 3u)) continue;
        if ((s >> 2) < lo) lo = s >> 2;
        if ((s >> 2) + (s & 3u) > hi) hi = (s >> 2) + (s & 3u);
    }
    if (lo > hi) lo = hi = 0;
}

// Appends a register write block as the sequencer fetches it (host1x INCR / NONINCR opcodes)
struct Block {
    uint32_t* out;
    uint32_t n = 0;
    void w(uint32_t v) { out[n++] = abi::cpu_to_le32(v); }
    void regs(uint32_t reg, bool incr, const uint32_t* v, uint32_t count) {
        w(incr ? op::incr(reg, count) : op::nonincr(reg, count));
        for (uint32_t i = 0; i < count; ++i) w(v[i]);
    }
    void regs(uint32_t reg, bool incr, const gpu::Vec<uint32_t>& v, uint32_t first, uint32_t count) {
        w(incr ? op::incr(reg, count) : op::nonincr(reg, count));
        for (uint32_t i = 0; i < count; ++i) w(first + i < v.size() ? v[first + i] : 0u);
    }
};

void port(Job& j, uint32_t reg, const gpu::Vec<uint32_t>& v, uint32_t n) {
    job_push(j, op::nonincr(reg, n));
    for (uint32_t i = 0; i < n; ++i) job_push(j, i < v.size() ? v[i] : 0u);
}

} // namespace

// ---- vertex programs ----

uint32_t vp_words(const vp::Program& p) { return 2u + p.insns() * 4u; }

void emit_vp(Job& j, const vp::Program& p) {
    job_reg(j, kVpUploadInstId, 0);
    port(j, kVpUploadInst, p.words, p.insns() * 4u);
}

bool vp_consts(const vp::Program& p, const P::CBuf* cb, const uint8_t* (*cpu)(const P::CBuf&, uint32_t&),
               uint32_t instance, gpu::Vec<uint32_t>& out) {
    if (!out.resize(p.consts.size() * 4u)) return false;
    for (size_t i = 0; i < p.consts.size(); ++i) {
        const vp::Const& c = p.consts[i];
        uint32_t* w = out.data() + i * 4u;
        for (uint32_t k = 0; k < 4; ++k) w[k] = 0;
        if (c.kind == vp::ConstKind::kImmediate) {
            for (uint32_t k = 0; k < 4; ++k) w[k] = c.value[k];
        } else if (c.kind == vp::ConstKind::kInstanceId) {
            w[0] = f2u(static_cast<float>(instance));
        } else if (c.buf < P::kMaxCbufs) {
            uint32_t bytes = 0;
            const uint8_t* src = cpu(cb[c.buf], bytes);
            for (uint32_t k = 0; k < 4 && src; ++k) {
                const uint64_t at = uint64_t{c.index} * 16u + k * 4u;
                if (at + 4u > bytes) break;
                __builtin_memcpy(&w[k], src + at, 4);
                if (c.to_float >> k & 1u) w[k] = f2u(static_cast<float>(static_cast<int32_t>(w[k])));
            }
        }
    }
    return true;
}

void emit_vp_consts(Job& j, const gpu::Vec<uint32_t>& w) {
    const uint32_t vec4s = static_cast<uint32_t>(w.size() / 4u);
    uint32_t first = 0, end = vec4s;
    if (j.vs_consts_valid && j.vs_consts.size() == w.size()) {
        const uint32_t* a = w.data();
        const uint32_t* b = j.vs_consts.data();
        while (first < end && !__builtin_memcmp(a + first * 4u, b + first * 4u, 16)) ++first;
        while (end > first && !__builtin_memcmp(a + (end - 1u) * 4u, b + (end - 1u) * 4u, 16)) --end;
        if (first == end) return;
    }
    if (!j.vs_consts.copy_from(w)) j.vs_consts_valid = false;
    else j.vs_consts_valid = true;
    job_reg(j, kVpUploadConstId, first * 4u);
    job_push(j, op::nonincr(kVpUploadConst, (end - first) * 4u));
    for (uint32_t i = first * 4u; i < end * 4u; ++i) job_push(j, w[i]);
}

// ---- fragment programs ----

float fp_const_value(const fp::Const& c, const FpConstCtx& x) {
    using T = fp::ConstType;
    const uint32_t u = c.offset / 2u < fp::kNumSamplers ? c.offset / 2u : 0u, axis = c.offset & 1u;
    switch (c.type) {
    case T::kImmediate: return c.value;
    case T::kUniform: case T::kUniformInt: case T::kUniformUint: {
        uint32_t bits = 0;
        if (!x.cb || uint64_t{c.offset} * 4u + 4u > x.cb_bytes) return 0.0f;
        __builtin_memcpy(&bits, x.cb + c.offset * 4u, 4);
        if (c.type == T::kUniformInt) return static_cast<float>(static_cast<int32_t>(bits));
        if (c.type == T::kUniformUint) return static_cast<float>(bits);
        return __builtin_bit_cast(float, bits);
    }
    case T::kBlendColor: return c.offset < 4 ? x.blend[c.offset] : 0.0f;
    case T::kTexScale: return x.tex_size[u][axis] > 0.0f ? 1.0f / x.tex_size[u][axis] : 0.0f;
    case T::kTexSize: return x.tex_size[u][axis];
    case T::kTexDescSize: return x.tex_desc_size[u][axis];
    case T::kFragCoordYScale: return x.frag_y[0];
    case T::kFragCoordYOffset: return x.frag_y[1];
    default: return 0.0f;
    }
}

void fp_const_words(const fp::Program& p, uint32_t chunk, const FpConstCtx& x, uint32_t out[fp::kNumConsts]) {
    for (uint32_t i = 0; i < fp::kNumConsts; ++i) {
        const size_t at = (size_t{chunk} * fp::kNumConsts + i) * 2u;
        if (at + 1u >= p.consts.size()) {
            out[i] = 0;
            continue;
        }
        const fp::Const& lo = p.consts[at];
        const fp::Const& hi = p.consts[at + 1u];
        if (lo.fx10 || hi.fx10)
            out[i] = fp::fx10_from_float(fp_const_value(lo, x)) | fp::fx10_from_float(fp_const_value(hi, x)) << 10;
        else
            out[i] = fp::fp20_from_float(fp_const_value(lo, x));
    }
}

uint32_t fp_chunks(const fp::Program& p, uint32_t start[fp::kMaxChunks + 1]) {
    uint32_t n = p.num_chunks > 1 && p.num_chunks <= fp::kMaxChunks ? p.num_chunks : 1u;
    start[0] = 0;
    for (uint32_t c = 1; c < n; ++c) start[c] = p.chunk_start[c];
    start[n] = p.num_exec;
    return n;
}

uint32_t fp_pio_words(const fp::Program& p) { return 3u + 6u * (p.num_exec + 1u) + 1u + p.num_mfu * 2u + p.num_alu * 8u + 2u; }

uint32_t fp_chunk_words(const fp::Program& p, uint32_t e0, uint32_t e1, bool consts) {
    uint32_t mlo, mhi, alo, ahi;
    sched_range(p.mfu_sched, e0, e1, mlo, mhi);
    sched_range(p.alu_sched, e0, e1, alo, ahi);
    const uint32_t n = e1 - e0;
    return 3u * 2u + 6u * (n + 1u) + 2u + (mhi > mlo ? (mhi - mlo) * 2u + 1u : 0u) + (ahi > alo ? (ahi - alo) * 8u + 1u : 0u) +
           (consts ? fp::kNumConsts + 1u : 0u);
}

void fp_chunk_block(const fp::Program& p, uint32_t e0, uint32_t e1, const uint32_t* consts, uint32_t* out) {
    Block b{out};
    const uint32_t zero = 0, n = e1 - e0;
    uint32_t mlo, mhi, alo, ahi;
    sched_range(p.mfu_sched, e0, e1, mlo, mhi);
    sched_range(p.alu_sched, e0, e1, alo, ahi);
    b.regs(kFpUploadInstIdCommon, true, &zero, 1);
    b.regs(kFpUploadMfuInstId, true, &zero, 1);
    b.regs(kFpUploadAluInstId, true, &zero, 1);
    b.regs(kFpPseqUploadInst, false, p.pseq, e0, n);
    b.regs(kFpPseqUploadInstBufferFlush, true, &zero, 1);
    b.w(op::nonincr(kFpUploadMfuSched, n));
    for (uint32_t e = e0; e < e1; ++e) b.w(rebase(e < p.mfu_sched.size() ? p.mfu_sched[e] : 0u, mlo));
    if (mhi > mlo) b.regs(kFpUploadMfuInst, false, p.mfu, mlo * 2u, (mhi - mlo) * 2u);
    b.regs(kFpUploadTexInst, false, p.tex, e0, n);
    b.w(op::nonincr(kFpUploadAluSched, n));
    for (uint32_t e = e0; e < e1; ++e) b.w(rebase(e < p.alu_sched.size() ? p.alu_sched[e] : 0u, alo));
    if (ahi > alo) b.regs(kFpUploadAluInst, false, p.alu, alo * 8u, (ahi - alo) * 8u);
    b.regs(kFpUploadAluInstComplement, false, p.alu_complement, e0, n);
    b.regs(kFpUploadDwInst, false, p.dw, e0, n);
    if (consts) b.regs(kFpConst0, true, consts, fp::kNumConsts);
}

uint32_t fp_emit_words(const fp::Program& p) {
    uint32_t start[fp::kMaxChunks + 1];
    const uint32_t chunks = fp_chunks(p, start);
    return 64u + fp::kNumConsts + 2u + (chunks > 1 ? 16u + 4u * chunks + 12u : fp_pio_words(p));
}

namespace {

// The sequencer fetches the chunk blocks from memory (NVIDIA cgc "shader stream", NvArdLoadFragmentProgram_PSEQ_DMA):
// per chunk 0x10000000 | words, block address, 0x20000000 | not last 0x2000 | last 0x4000 | EXECs, 0, and for
// 1 < chunks < 8 the end entry 0x40000000 | (0x20 - 2 * chunks), 0. Verified on Tegra30 with one and two chunks.
bool fp_dma(Job& j, const fp::Program& p, const FpEmit& e, const uint32_t* start, uint32_t chunks) {
    Device& d = j.drv->dev;
    uint32_t iova[fp::kMaxChunks] = {}, words[fp::kMaxChunks] = {};
    for (uint32_t c = 0; c < chunks; ++c) {
        uint32_t consts[fp::kNumConsts];
        fp_const_words(p, c, *e.consts, consts);
        words[c] = fp_chunk_words(p, start[c], start[c + 1], chunks > 1);
        uint8_t* cpu = nullptr;
        if (!j.arena.alloc(d, d.gr3d, words[c] * 4u, 64, cpu, iova[c])) return false;
        fp_chunk_block(p, start[c], start[c + 1], chunks > 1 ? consts : nullptr, reinterpret_cast<uint32_t*>(cpu));
    }
    if (chunks > 1 && e.pixel_spill[0] && e.pixel_spill[1]) {
        for (uint32_t u = 0; u < 2; ++u) {
            job_reg(j, kUnitMask, 1u << u);
            job_regs(j, kPixelSpill, &e.pixel_spill[u], 1);
        }
        job_reg(j, kUnitMask, kUnitBoth);
        j.forget(kPixelSpill, 1);
    }
    // the sequencer fetches right away: the draws before must be done (a fetch behind a draw locked the unit up)
    job_reg(j, 0x00d, 0);
    job_sync(j, kCondOpDone);
    job_wait_self(j);
    job_reg(j, kFpPseqQuadId, 0);
    job_reg(j, kFpPseqUnk503, 0);
    const bool end = chunks > 1 && chunks < 8;
    const uint32_t n = 4u * chunks + (end ? 2u : 0u), total = n < 10u ? 10u : n;
    job_push(j, op::incr(kFpPseqEngineInst, total));
    for (uint32_t c = 0; c < chunks; ++c) {
        job_push(j, 0x10000000u | words[c]);
        job_push(j, iova[c]);
        job_push(j, 0x20000000u | (c + 1u < chunks || chunks == 1 ? 0x2000u : 0u) | (c + 1u == chunks ? 0x4000u : 0u) |
                        (start[c + 1] - start[c]));
        job_push(j, 0);
    }
    if (end) job_push(j, 0x40000000u | (0x20u - 2u * chunks)), job_push(j, 0);
    for (uint32_t i = n; i < total; ++i) job_push(j, 0);
    j.forget(kFpPseqEngineInst, 32);
    j.fp_dma = true;
    // the constant registers hold the last chunk's now
    if (chunks > 1) j.forget(kFpConst0, fp::kNumConsts);
    return true;
}

void fp_pio(Job& j, const fp::Program& p) {
    const uint32_t n = p.num_exec;
    job_reg(j, kFpUploadInstIdCommon, 0);
    job_reg(j, kFpUploadMfuInstId, 0);
    job_reg(j, kFpUploadAluInstId, 0);
    port(j, kFpPseqUploadInst, p.pseq, n);
    job_reg(j, kFpPseqUploadInstBufferFlush, 0);
    port(j, kFpUploadMfuSched, p.mfu_sched, n);
    if (p.num_mfu) port(j, kFpUploadMfuInst, p.mfu, p.num_mfu * 2u);
    port(j, kFpUploadTexInst, p.tex, n);
    port(j, kFpUploadAluSched, p.alu_sched, n);
    if (p.num_alu) port(j, kFpUploadAluInst, p.alu, p.num_alu * 8u);
    port(j, kFpUploadAluInstComplement, p.alu_complement, n);
    port(j, kFpUploadDwInst, p.dw, n);
}

} // namespace

bool emit_fp(Job& j, const fp::Program& p, const FpEmit& e) {
    const uint32_t slots = pseq_slots(e.t30);
    uint32_t start[fp::kMaxChunks + 1];
    const uint32_t chunks = fp_chunks(p, start);
    const bool dma = chunks > 1, changed = j.fs_id != e.id || dma;
    const uint32_t rows = p.alu_buffer_size ? p.alu_buffer_size : 1u;
    // a program upload writes its parameters and constants again, list position and quad id reset first
    // (NVIDIA's loaders; skipped equal constants read wrong after a program change, grate)
    if (changed) {
        job_reg(j, kFpPseqUnk503, 0);
        job_reg(j, kFpPseqQuadId, 0);
        j.forget(kAluBufferSize, 1), j.forget(kFpPseqCfg, 1), j.forget(kFpPseqDwCfg, 3);
        j.forget(kFpPseqEngineInst, 1), j.forget(kFpConst0, fp::kNumConsts);
    }
    job_emit(j, kAluBufferSize, (rows - 1u) | ((slots - 1u) / (rows * 4u)) << 24);
    if (e.t30) {
        // libardrv: one batch programs without the slot count, fetched ones without 0x100 << 14; bit 3 only
        // without register spill rows
        const uint32_t low = 0x7u | (p.spill_rows ? 0u : 0x8u);
        job_emit(j, kFpPseqCfg, p.num_exec == rows && !dma ? low : (dma ? 0u : 0x100u << 14) | slots << 4 | low);
    } else {
        job_emit(j, kFpPseqCfg, 0x2200u << 16 | 0x32u << 16 | slots << 4 | 0xfu);
    }
    const uint32_t last = start[chunks - 1];
    job_emit(j, kFpPseqDwCfg, (p.pseq_to_dw_exec_nb > last ? p.pseq_to_dw_exec_nb - last : 0u) << 6);
    if (!dma) {
        if (j.fp_dma) j.forget(kFpPseqEngineInst, 1), j.fp_dma = false;
        job_emit(j, kFpPseqEngineInst, 0x20006000u | p.num_exec);
    }
    job_emit(j, kLateTest, p.discards && e.stencil ? 0x60u : 0x48u);
    if (chunks == 1) {
        uint32_t consts[fp::kNumConsts];
        fp_const_words(p, 0, *e.consts, consts);
        job_emit_regs(j, kFpConst0, consts, fp::kNumConsts);
    }
    // a split program is fetched for every draw: after a draw the sequencer is not back at its list's start (grate)
    if (j.fs_id == e.id && !dma) return true;
    j.fs_id = e.id;
    if (dma) return fp_dma(j, p, e, start, chunks);
    fp_pio(j, p);
    return true;
}

// ---- linker ----

void link(const fp::Program& fs, const vp::Program& vs, bool flat_colors, Link& out) {
    struct Instr {
        uint32_t exp, row, source, latter;
        bool pos_z;
    };
    Instr in[kMaxLinks];
    uint32_t n = 0;
    out = {};
    for (size_t k = 0; k < fs.varyings.size(); ++k) {
        const fp::Varying& v = fs.varyings[k];
        const S::Sem sem = fp::semantic_sem(v.semantic);
        const uint32_t index = fp::semantic_index(v.semantic);
        uint32_t exp = 0, source = 0;
        bool flat = v.flat || (flat_colors && (sem == S::Sem::kColor || sem == S::Sem::kBackColor));
        if (sem == S::Sem::kPointCoord) {
            source = kPointCoordSource, flat = false;
        } else if (sem != S::Sem::kPosition) {
            // a varying the vertex program does not write is undefined: export 0
            for (size_t e = 0; e < vs.exports.size(); ++e)
                if (vs.exports[e].sem == sem && vs.exports[e].index == index) {
                    exp = static_cast<uint32_t>(e);
                    break;
                }
        }
        uint32_t i = 0;
        while (i < n && !(in[i].exp == exp && in[i].source == source && in[i].row == v.tram_row && !in[i].pos_z &&
                          !((in[i].latter >> (v.component * 4u + 2u)) & 3u)))
            ++i;
        if (i == n) {
            if (n == kMaxLinks) {
                out.overflow = true;
                return;
            }
            in[n++] = {exp, v.tram_row, source, 0, false};
        }
        in[i].latter |= (v.tram_comp | static_cast<uint32_t>(v.type) << 2) << (v.component * 4u);
        if (flat) in[i].latter |= 1u << (16u + v.component);
    }
    // the depth fetch: position z to TRAM row 0 w with the VEC4 z select, TRAM untouched (grate docs)
    if (fs.zfetch) {
        if (n == kMaxLinks) {
            out.overflow = true;
            return;
        }
        in[n++] = {0, 0, 0, 3u | static_cast<uint32_t>(fp::Tram::kFp20) << 2, true};
    }
    if (!n) in[n++] = {0, 0, 0, 0, false};
    for (uint32_t i = 0; i < n; ++i) {
        out.words[i * 2u] = (in[i].pos_z ? 1u : 0u) | in[i].exp << 3 | in[i].row << 9 | in[i].source << 16;
        out.words[i * 2u + 1u] = in[i].latter;
    }
    out.n = n;
}

void emit_linker(Job& j, const Link& l, uint32_t cull, uint32_t tram_rows) {
    const uint32_t rows = tram_rows ? tram_rows : 1u;
    job_emit(j, kCullFaceLinkerSetup, kLinkerUnk | cull | (l.n - 1u) << 5);
    job_emit_regs(j, kLinkerInst0, l.words, l.n * 2u);
    job_emit(j, kTramSetup, rows << 8 | 64u / rows);
}

} // namespace fb::tegra::gr3d
