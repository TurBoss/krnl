// Adreno 7xx: shaders of gpu-srv and compute dispatches
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/mem.h"
#include "drivers/qcom-adreno/cs.h"
#include "drivers/qcom-adreno/hooks.h"
#include "drivers/qcom-adreno/ir3_cg.h"

namespace fb::adreno {

namespace {

constexpr uint32_t kComputeStage = 2; // gpu::pipe::State constants and textures of compute

} // namespace

gpu::pipe::Shader* Driver::shader_create(const gpu::shader::Module& m) {
    if (!ready_) return fail("not ready"), nullptr;
    if (m.stage != gpu::shader::Stage::kCompute && m.stage != gpu::shader::Stage::kVertex &&
        m.stage != gpu::shader::Stage::kFragment)
        return fail("no code generator for the stage"), nullptr;
    HwShader* s = usr::make<HwShader>();
    if (!s) return fail("no memory"), nullptr;
    const char* err = nullptr;
    uint8_t* cpu = nullptr;
    s->stage = m.stage;
    if (ir3::compile(m, ir3::Gen::kA7xx, s->code, &err) && m.stage == gpu::shader::Stage::kCompute &&
        s->code.prog.constlen > cs_max_const_vec4(*chip_))
        err = "too many constants", s->code.words.clear();
    if (!s->code.words.size() ||
        !space_.take(uint64_t(s->code.words.size()) * 4, s->off, cpu, s->size, true)) {
        usr::destroy(s);
        return fail(err ? err : "no shader memory"), nullptr;
    }
    __builtin_memcpy(cpu, s->code.words.data(), s->code.words.size() * 4);
    s->code.prog.iova = mem::Space::iova(s->off);
    return reinterpret_cast<gpu::pipe::Shader*>(s);
}

void Driver::shader_destroy(gpu::pipe::Shader* sh) {
    HwShader* s = hw(sh);
    if (!s) return;
    if (s->size) (void)space_.give(s->off);
    usr::destroy(s);
}

bool Driver::stage_consts(const ir3::Compiled& c, const gpu::pipe::State& st, uint32_t stage,
                          const uint32_t groups[3], gpu::Vec<uint32_t>& out) {
    // Constant buffers are copied into the constant upload when recorded
    usr::Vec<const uint8_t*> cb_cpu;
    usr::Vec<uint32_t> cb_bytes;
    usr::Vec<uint64_t> sb_iova, sb_bytes;
    for (const ir3::CbufRange& r : c.cbufs) {
        if (r.binding >= gpu::pipe::kMaxCbufs) return fail("constant buffer");
        const gpu::pipe::CBuf& b = st.cb[stage][r.binding];
        const uint8_t* cpu = b.cpu ? b.cpu : cpu_of(b.mem.vram, b.bytes);
        if (b.bytes && !cpu) return fail("constant buffer not CPU visible");
        if (!cb_cpu.push(cpu) || !cb_bytes.push(b.bytes)) return fail("no memory");
    }
    const bool compute = stage == kComputeStage;
    for (const ir3::SbufBinding& b : c.sbufs) {
        if (b.binding >= (compute ? gpu::pipe::kMaxStorageBufs : gpu::pipe::kMaxGfxStorageBufs))
            return fail("storage buffer");
        const gpu::pipe::Mem& m = compute ? st.sbuf[b.binding] : st.gfx_sbuf[stage][b.binding];
        if (!sb_iova.push(m.size ? mem::Space::iova(m.vram) : 0) || !sb_bytes.push(m.size)) return fail("no memory");
    }
    ir3::ConstInputs in;
    in.cbuf = cb_cpu.data(), in.cbuf_bytes = cb_bytes.data();
    in.sbuf_iova = sb_iova.data(), in.sbuf_bytes = sb_bytes.data();
    for (uint32_t i = 0; i < 3; ++i) in.groups[i] = groups ? groups[i] : 1;
    return ir3::fill_consts(c, in, out) || fail("constants");
}

bool Driver::dispatch_supported(const gpu::pipe::State& st, const gpu::pipe::Dispatch& d) {
    const HwShader* s = hw(st.cs);
    if (!s || s->stage != gpu::shader::Stage::kCompute) return fail("no compute shader");
    if (d.indirect.size) return fail("indirect dispatch");
    if (s->code.prog.pvt_per_fiber || s->code.prog.pvt_per_sp) return fail("private memory");
    for (const ir3::CbufRange& c : s->code.cbufs) {
        const gpu::pipe::CBuf& b = st.cb[kComputeStage][c.binding];
        if (c.binding >= gpu::pipe::kMaxCbufs || (!b.cpu && b.bytes && !cpu_of(b.mem.vram, b.bytes)))
            return fail("constant buffer");
    }
    for (const ir3::SbufBinding& b : s->code.sbufs)
        if (b.binding >= gpu::pipe::kMaxStorageBufs) return fail("storage buffer");
    return true;
}

bool Driver::dispatch(const gpu::pipe::State& st, const gpu::pipe::Dispatch& d) {
    if (!dispatch_supported(st, d)) return false;
    const HwShader* s = hw(st.cs);
    const ir3::Compiled& c = s->code;
    gpu::Vec<uint32_t> consts;
    if (!stage_consts(c, st, kComputeStage, d.groups, consts)) return false;

    cs::Dispatch dd;
    for (uint32_t i = 0; i < 3; ++i) dd.local[i] = c.local_size[i], dd.groups[i] = d.groups[i];
    dd.consts = consts.data(), dd.const_vec4 = c.const_vec4;
    if (!d.groups[0] || !d.groups[1] || !d.groups[2]) return true;
    end_pass();
    const size_t mk = q_.mark();
    pm4::Writer& o = q_.cmd();
    // Earlier writes of the 2D engine and the CPU reach the shader through UCHE
    o.event(pm4::kCacheInvalidate7);
    if (!o.ok || !cs::emit(q_.words(), c.prog, dd)) return undo(mk, "dispatch");
    return true;
}

} // namespace fb::adreno
