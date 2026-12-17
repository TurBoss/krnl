// Shader execution runtime backed unconditionally by the rivr native JIT
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/interp.h"
#include "core/mem.h"
#include "core/shader/jit.h"

namespace gpu::shader::interp {
namespace {

constexpr uint32_t kNone = 0xffffffffu;

} // namespace

struct Program {
    Info info{};
    Vec<Io> ins, outs;
    Vec<uint32_t> imm;
    struct Cb {
        uint16_t binding;
        uint32_t base, vec4s;
    };
    Vec<Cb> cbs;
    Vec<uint32_t> pass; // Info::pass: input of each output
    uint32_t uni_vec4s = 0, code_len = 0, state_regs = 0;
    jit::Compiled* jit = nullptr;
};

namespace {

const Program::Cb* find_cb(const Program& p, uint16_t binding) {
    for (const Program::Cb& c : p.cbs)
        if (c.binding == binding) return &c;
    return nullptr;
}

} // namespace

Program* create(const Module& m) {
    Program* p = gpu::make<Program>();
    if (!p) return nullptr;
    Info& inf = p->info;
    inf.stage = m.stage, inf.temps = m.temps, inf.early_depth = m.early_depth, inf.color0_all = m.color0_all;
    inf.per_sample = per_sample(m);
    inf.inputs = static_cast<uint32_t>(m.inputs.size()), inf.outputs = static_cast<uint32_t>(m.outputs.size());
    for (uint32_t k = 0; k < 3; ++k) inf.local_size[k] = m.local_size[k];
    inf.shared_bytes = m.shared_bytes;
    inf.gs_in = m.gs_in, inf.gs_out = m.gs_out, inf.gs_max_vertices = m.gs_max_vertices, inf.gs_invocations = m.gs_invocations;
    inf.vertices = m.stage == Stage::kGeometry ? gs_prim_vertices(m.gs_in) : vertex_arrays(m.stage) ? kMaxPatchVertices : 1;
    inf.patch_vertices = m.patch_vertices, inf.domain = m.domain, inf.spacing = m.spacing, inf.ccw = m.ccw, inf.point_mode = m.point_mode;
    p->ins.append(m.inputs.data(), m.inputs.size());
    p->outs.append(m.outputs.data(), m.outputs.size());
    p->imm.append(m.imm.data(), m.imm.size());
    uint32_t base = static_cast<uint32_t>(m.imm.size() / 4);
    for (const ConstBuf& c : m.cbufs) {
        p->cbs.push({c.binding, base, c.vec4s});
        base += c.vec4s;
    }
    p->uni_vec4s = base;
    p->code_len = static_cast<uint32_t>(m.code.size());
    p->state_regs = jit::state_regs(m);
    for (const Io& o : m.outputs) inf.writes_depth |= o.sem == Sem::kDepth;
    inf.straight = true;

    bool ok = true;
    for (const Inst& in : m.code) {
        if (in.op >= Op::kCount) {
            ok = false;
            break;
        }
        const OpInfo& oi = op_info(in.op);
        const bool st_op = in.op == Op::kStG || in.op == Op::kStS || in.op == Op::kStImg;
        inf.straight &= oi.cls != OpClass::kCtl && !st_op && in.op != Op::kAtomG && in.op != Op::kAtomS && in.op != Op::kAtomImg;
        inf.barrier |= in.op == Op::kBarrier;
        inf.stores |= in.op == Op::kStG || in.op == Op::kStImg || in.op == Op::kAtomG || in.op == Op::kAtomImg;
        inf.kills |= in.op == Op::kKill || in.op == Op::kDemote;
        inf.derivs |= in.op == Op::kDdx || in.op == Op::kDdy || in.op == Op::kTex || in.op == Op::kTxb || in.op == Op::kTxp ||
                     in.op == Op::kLodq;
    }
    if (m.stage != Stage::kFragment) inf.derivs = false;
    if (m.stage == Stage::kTessCtrl) inf.straight = false;
    ok = ok && p->pass.resize(inf.outputs);
    for (uint32_t& i : p->pass) i = kNone;
    inf.pass = ok;
    for (const Inst& in : m.code) {
        const Src& s = in.src[0];
        inf.pass = inf.pass && in.op == Op::kMov && s.file == File::kInput && s.rel == kNoRel && !s.abs && !s.neg &&
                   s.swizzle == kSwzId && in.dst.file == File::kOutput && in.dst.rel == kNoRel && !in.dst.sat &&
                   in.dst.mask == kMaskAll && s.index < inf.inputs && in.dst.index < inf.outputs;
        if (inf.pass) p->pass[in.dst.index] = s.index;
    }
    for (uint32_t i : p->pass) inf.pass = inf.pass && i != kNone;
    if (!ok || p->ins.failed() || p->outs.failed() || p->imm.failed() || p->cbs.failed()) {
        gpu::destroy(p);
        return nullptr;
    }
    if (!m.code.empty()) {
        Vec<uint32_t> cb_bases, cb_vec4s;
        Vec<uint16_t> cb_bindings;
        if (!cb_bases.resize(p->cbs.size()) || !cb_vec4s.resize(p->cbs.size()) || !cb_bindings.resize(p->cbs.size())) {
            gpu::destroy(p);
            return nullptr;
        }
        for (size_t i = 0; i < p->cbs.size(); ++i) {
            cb_bases[i] = p->cbs[i].base;
            cb_bindings[i] = p->cbs[i].binding;
            cb_vec4s[i] = p->cbs[i].vec4s;
        }
        p->jit = jit::compile(m, cb_bases.data(), cb_bindings.data(), cb_vec4s.data(),
                              static_cast<uint32_t>(p->cbs.size()), p->info.vertices);
        if (!p->jit) {
            gpu::destroy(p);
            return nullptr;
        }
    }
    return p;
}

void destroy(Program* p) {
    if (p && p->jit) {
        jit::destroy(p->jit);
        p->jit = nullptr;
    }
    gpu::destroy(p);
}

const Info& info(const Program* p) { return p->info; }
const Io& input(const Program* p, uint32_t i) { return p->ins[i]; }
const Io& output(const Program* p, uint32_t i) { return p->outs[i]; }

uint32_t find_output(const Program* p, Sem sem, uint8_t index) {
    for (uint32_t o = 0; o < p->info.outputs; ++o)
        if (p->outs[o].sem == sem && p->outs[o].index == index) return o;
    return ~0u;
}

uint32_t pass_input(const Program* p, uint32_t output) { return p->pass[output]; }

bool Machine::bind(const Program* p) {
    p_ = p;
    const Info& inf = p->info;
    inputs_ = inf.inputs, in_base_ = inf.temps, out_base_ = inf.temps + inf.inputs * inf.vertices;
    if (!file_.resize(size_t{out_base_ + inf.outputs + p->state_regs} * kGroups) || !uni_.resize(size_t{p->uni_vec4s} * 4))
        return false;
    for (Reg& r : file_) r = Reg{};
    for (size_t i = 0; i < uni_.size(); ++i) uni_[i] = i < p->imm.size() ? p->imm[i] : 0;
    return true;
}

void Machine::set_cbuf(uint16_t binding, const uint8_t* bytes, uint64_t n) {
    const Program::Cb* cb = find_cb(*p_, binding);
    if (!cb) return;
    uint8_t* dst = reinterpret_cast<uint8_t*>(uni_.data() + size_t{cb->base} * 4);
    const uint64_t cap = uint64_t{cb->vec4s} * 16, k = bytes ? (n < cap ? n : cap) : 0;
    for (uint64_t i = 0; i < k; ++i) dst[i] = bytes[i];
    for (uint64_t i = k; i < cap; ++i) dst[i] = 0;
}

uint32_t Machine::run(uint32_t lanes, bool quad) {
    start(lanes, quad, false);
    resume();
    return s_.lanes & ~s_.killed;
}

void Machine::start(uint32_t lanes, bool quad, bool barriers) {
    s_ = {};
    s_.lanes = s_.exec = lanes & ((1u << kRunLanes) - 1), s_.quad = quad, s_.barriers = barriers;
    s_.ng = 1;
    while (s_.ng < kGroups && s_.exec >> (kLanes * s_.ng)) ++s_.ng;
    for (uint32_t o = 0; o < p_->info.outputs; ++o)
        for (uint32_t g = 0; g < s_.ng; ++g) *out(o, g) = Reg{};
    if (!s_.exec) s_.pc = p_->code_len;
    executed_ = 0;
}

bool Machine::fork(Context& c) const {
    c.s = s_;
    return c.file.copy_from(file_);
}

bool Machine::clone_from(const Machine& src) {
    s_ = src.s_;
    mem_ = src.mem_, mem_user_ = src.mem_user_;
    interp_ = src.interp_, interp_user_ = src.interp_user_;
    emit_ = src.emit_, emit_user_ = src.emit_user_;
    p_ = src.p_;
    in_base_ = src.in_base_, out_base_ = src.out_base_, executed_ = 0, group_ = 0, inputs_ = src.inputs_;
    patch_ = src.patch_;
    tex_ = src.tex_, tex_user_ = src.tex_user_;
    return file_.copy_from(src.file_) && uni_.copy_from(src.uni_);
}

void Machine::sync_inputs_from(const Machine& src) {
    s_ = src.s_;
    executed_ = 0;
    group_ = 0;
    if (file_.size() == src.file_.size() && !file_.empty())
        __builtin_memcpy(file_.data(), src.file_.data(), file_.size() * sizeof(Reg));
}

void Machine::swap(Context& c) {
    const State s = s_;
    s_ = c.s, c.s = s;
    Vec<Reg> f(static_cast<Vec<Reg>&&>(file_));
    file_ = static_cast<Vec<Reg>&&>(c.file);
    c.file = static_cast<Vec<Reg>&&>(f);
}

bool Machine::resume() {
    if (!s_.exec || !p_->jit) {
        executed_ = 0;
        return true;
    }
    jit::RunCtx ctx{file_.data(),
                    uni_.data(),
                    s_.lanes,
                    s_.killed,
                    s_.ng,
                    s_.quad ? 1u : 0u,
                    in_base_,
                    s_.barriers ? 1u : 0u,
                    s_.pc,
                    0u,
                    0u,
                    tex_user_,
                    tex_,
                    mem_user_,
                    mem_,
                    emit_user_,
                    emit_,
                    interp_user_,
                    interp_,
                    &group_,
                    patch_,
                    patch_vtx_,
                    p_->info.outputs};
    jit::run(p_->jit, &ctx);
    s_.killed = ctx.killed;
    s_.pc = ctx.barrier_id;
    executed_ = p_->code_len + ctx.loop_insts;
    return ctx.waiting == 0;
}

} // namespace gpu::shader::interp
