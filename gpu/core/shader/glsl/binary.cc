// GLSL linker: linked programs as binaries (GL_ARB_get_program_binary)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/pipe.h"
#include "core/shader/glsl/internal.h"

namespace gpu::shader::glsl {

using namespace detail;

namespace {

constexpr uint32_t kMagic = 0x474c5042; // "GLPB", native byte order: binaries do not move between machines
constexpr uint32_t kFormat = 7;         // bumped when a field changes its meaning or its place below

uint32_t hash(const uint8_t* p, size_t n, uint32_t h) {
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x01000193u;
    return h;
}

struct Shape {
    uint8_t cols, rows;
};

// Columns and components of one of a type, 0 for values that are no type
constexpr Shape shape(GlType type) {
    constexpr Shape kMat[9] = {{2, 2}, {3, 3}, {4, 4}, {2, 3}, {2, 4}, {3, 2}, {3, 4}, {4, 2}, {4, 3}};
    const uint32_t t = static_cast<uint32_t>(type);
    auto in = [&](GlType first, GlType last) { return type >= first && type <= last; };
    auto from = [&](GlType first) { return t - static_cast<uint32_t>(first); };
    if (in(GlType::kMat2, GlType::kMat4)) return kMat[from(GlType::kMat2)];
    if (in(GlType::kMat2x3, GlType::kMat4x3)) return kMat[3u + from(GlType::kMat2x3)];
    if (in(GlType::kDMat2, GlType::kDMat4x3)) return kMat[from(GlType::kDMat2)];
    constexpr GlType kVecs[] = {GlType::kVec2, GlType::kIVec2, GlType::kBVec2, GlType::kUVec2, GlType::kDVec2};
    for (GlType v : kVecs)
        if (from(v) < 3u) return {1, static_cast<uint8_t>(2u + from(v))};
    const bool scalar = type == GlType::kNone || in(GlType::kInt, GlType::kFloat) || type == GlType::kDouble || type == GlType::kBool ||
                        in(GlType::kSampler1D, GlType::kSampler2DRectShadow) || in(GlType::kSampler1DArray, GlType::kUSamplerBuffer) ||
                        in(GlType::kSamplerCubeArray, GlType::kUSamplerCubeArray) || in(GlType::kSampler2DMS, GlType::kUSampler2DMSArray) ||
                        is_image(type) || type == GlType::kAtomicCounter;
    return {scalar, scalar};
}

struct Header {
    uint32_t magic, version, bytes, sum;
};

template <class T> struct Plain { using Type = T; };
template <class T> struct Plain<const T> { using Type = T; };
template <class T, class U> concept Is = __is_same(typename Plain<T>::Type, U);

// Values an enum has in a binary that is not altered
bool known(Sem v) { return v <= Sem::kHelper; }
bool known(TexTarget v) { return v <= TexTarget::kBuffer; }
bool known(TexRet v) { return v <= TexRet::kUint; }
bool known(GlType v) { return !!shape(v).rows; }

struct Save {
    Vec<uint8_t>& out;
    bool ok = true;

    void raw(const void* p, size_t n) { ok = ok && out.append(static_cast<const uint8_t*>(p), n); }
    template <class T> void value(const T& v) { raw(&v, sizeof(v)); }
    void flag(const bool& v) { value(static_cast<uint8_t>(v)); }
    template <class T> void name(const T& v) { value(v); }
    template <class T> void list(const Vec<T>& v) {
        value(static_cast<uint32_t>(v.size()));
        if constexpr (!__is_class(T)) raw(v.data(), v.size() * sizeof(T));
        else for (const T& e : v) one(*this, e);
    }
    void module(const Module& m) {
        Vec<uint8_t> wire;
        ok = ok && serialize(m, wire);
        list(wire);
    }
};

struct Load {
    const uint8_t* p;
    size_t left;
    bool ok = true;

    void raw(void* d, size_t n) {
        if (!(ok = ok && n <= left)) return;
        if (n) __builtin_memcpy(d, p, n);
        p += n, left -= n;
    }
    template <class T> void value(T& v) { raw(&v, sizeof(v)); }
    void flag(bool& v) {
        uint8_t b = 0;
        value(b);
        ok = ok && b <= 1, v = b != 0;
    }
    template <class T> void name(T& v) {
        T r{};
        value(r);
        if ((ok = ok && known(r))) v = r;
    }
    template <class T> void list(Vec<T>& v) {
        uint32_t n = 0;
        value(n);
        if constexpr (!__is_class(T)) {
            ok = ok && n <= left / sizeof(T) && v.resize(n);
            if (ok) raw(v.data(), n * sizeof(T));
        } else {
            for (; ok && n; --n) {
                T e;
                one(*this, e);
                ok = ok && v.push(e);
            }
        }
    }
    void module(Module& m) {
        Vec<uint8_t> wire;
        list(wire);
        ok = ok && deserialize(wire.data(), wire.size(), m);
    }
};

template <class A, class T> void one(A& a, T& v) {
    using V = typename Plain<T>::Type;
    if constexpr (__is_same(V, bool)) a.flag(v);
    else if constexpr (__is_enum(V)) a.name(v);
    else if constexpr (__is_class(V) || __is_union(V)) fields(a, v);
    else if constexpr (requires { v[0]; })
        for (auto& e : v) one(a, e);
    else a.value(v);
}
template <class A, class... T> void all(A& a, T&... v) { (one(a, v), ...); }

// The fields of each structure, in one order for both directions. The bindings name every member: a new one that is
// missing here does not compile.
template <class A, class T> void fields(A& a, Vec<T>& v) { a.list(v); }
template <class A, class T> void fields(A& a, const Vec<T>& v) { a.list(v); }
template <class A, Is<Module> T> void fields(A& a, T& v) { a.module(v); }
template <class A, Is<StageWords> T> void fields(A& a, T& v) {
    auto& [words] = v;
    all(a, words);
}
template <class A, Is<Uniform> T> void fields(A& a, T& v) {
    auto& [name, type, array, is_array, offset, cols, rows, sampler, location, builtin, draw_param, has_init, binding, stages, block, counter,
           block_offset, array_stride, matrix_stride, row_major, unsized, top_size, top_stride, image, subroutine] = v;
    all(a, name, type, array, is_array, offset, cols, rows, sampler, location, builtin, draw_param, has_init, binding, stages, block, counter,
        block_offset, array_stride, matrix_stride, row_major, unsized, top_size, top_stride, image, subroutine);
}
template <class A, Is<Subroutine> T> void fields(A& a, T& v) {
    auto& [name, index, stage] = v;
    all(a, name, index, stage);
}
template <class A, Is<SubUniform> T> void fields(A& a, T& v) {
    auto& [name, uniform, location, array, compat, ncompat, stage, is_array] = v;
    all(a, name, uniform, location, array, compat, ncompat, stage, is_array);
}
template <class A, Is<UniformLoc> T> void fields(A& a, T& v) {
    auto& [uniform, element] = v;
    all(a, uniform, element);
}
template <class A, Is<UniformBlock> T> void fields(A& a, T& v) {
    auto& [name, size, binding, stages, cbuf] = v;
    all(a, name, size, binding, stages, cbuf);
}
template <class A, Is<StorageBlock> T> void fields(A& a, T& v) {
    auto& [name, size, binding, stages, writes, slot] = v;
    all(a, name, size, binding, stages, writes, slot);
}
template <class A, Is<ImageUnit> T> void fields(A& a, T& v) {
    auto& [uniform, element, stages, writes, ms, unit] = v;
    all(a, uniform, element, stages, writes, ms, unit);
}
template <class A, Is<Attribute> T> void fields(A& a, T& v) {
    auto& [name, type, location, locs, array, builtin, is_array] = v;
    all(a, name, type, location, locs, array, builtin, is_array);
}
template <class A, Is<AttribHalf> T> void fields(A& a, T& v) {
    auto& [location, input] = v;
    all(a, location, input);
}
template <class A, Is<FragOutput> T> void fields(A& a, T& v) {
    auto& [name, type, location, array, is_array, index] = v;
    all(a, name, type, location, array, is_array, index);
}
template <class A, Is<Captured> T> void fields(A& a, T& v) {
    auto& [name, type, size, buffer, offset] = v;
    all(a, name, type, size, buffer, offset);
}
template <class A, Is<CaptureDecl> T> void fields(A& a, T& v) {
    auto& [sem, index, first, count, buffer, offset, stream, unused] = v;
    all(a, sem, index, first, count, buffer, offset, stream, unused);
}
template <class A, Is<IoVar> T> void fields(A& a, T& v) {
    auto& [name, location, component, slot, slots, patch] = v;
    all(a, name, location, component, slot, slots, patch);
}
template <class A, Is<Resource> T> void fields(A& a, T& v) {
    auto& [name, type, array, location, step, component, index, stages, is_array, builtin, patch] = v;
    all(a, name, type, array, location, step, component, index, stages, is_array, builtin, patch);
}
template <class A, Is<SamplerUnit> T> void fields(A& a, T& v) {
    auto& [uniform, element, target, stages, ret, buffer, scalar, unit] = v;
    all(a, uniform, element, target, stages, ret, buffer, scalar, unit);
}
// All but ok, no_memory and the log
template <class A, Is<Program> T> void fields(A& a, T& v) {
    auto& [ok, no_memory, compute, vs, fs, gs, tc, te, vs_full, has_gs, has_tc, has_te, strings, uniforms, active_uniforms, locations, blocks, storage,
           counters, buffer_vars, samplers, images, attribs, attrib_halves, frag_outputs, captured, capture_decls, capture_stride,
           capture_separate, defaults, uniform_vec4s, spare, sampler_lod, sbuf_size, image_size, tex_samples, varying_vec4s, color_outputs,
           int_outputs, clip_distances, cull_distances, color_qualified, flags, separable, io_in, io_out, inputs, outputs, subroutines,
           sub_uniforms, sub_compat, log] = v;
    all(a, compute, vs, fs, gs, tc, te, vs_full, has_gs, has_tc, has_te, strings, uniforms, active_uniforms, locations, blocks, storage, counters,
        buffer_vars, samplers, images, attribs, attrib_halves, frag_outputs, captured, capture_decls, capture_stride, capture_separate, defaults,
        uniform_vec4s, spare, sampler_lod, sbuf_size, image_size, tex_samples, varying_vec4s, color_outputs, int_outputs, clip_distances,
        cull_distances, color_qualified, flags, separable, io_in, io_out, inputs, outputs, subroutines, sub_uniforms, sub_compat);
}

// [first, first + n) within limit
bool within(uint64_t first, uint64_t n, uint64_t limit) { return first <= limit && n <= limit - first; }

// Whether what a binary says about its program fits together, since nothing that uses a program checks its indices
struct Check {
    const Program& p;
    const Options& opt;

    bool name(uint32_t at) const { return at < p.strings.size(); }
    template <class T> bool names(const Vec<T>& v) const {
        for (const T& e : v)
            if (!name(e.name)) return false;
        return true;
    }
    static bool stages(uint32_t mask) { return !(mask >> kLinkStages); }
    template <class T, size_t N> static bool units(const T (&unit)[N], uint32_t limit) {
        for (T u : unit)
            if (u >= limit) return false;
        return true;
    }
    bool element(uint32_t uniform, uint32_t k) const { return uniform < p.uniforms.size() && k < p.uniforms[uniform].array; }

    bool modules() const {
        constexpr Stage kStage[kLinkStages] = {Stage::kVertex, Stage::kFragment, Stage::kGeometry, Stage::kTessCtrl, Stage::kTessEval};
        if (p.compute) return p.vs.stage == Stage::kCompute && !p.has_gs && !p.has_tc && !p.has_te && p.vs_full.code.empty();
        if (!p.vs_full.code.empty() && (p.vs_full.stage != Stage::kVertex || p.last() != kLinkVertex)) return false;
        for (uint32_t s = 0; s < kLinkStages; ++s)
            if (p.has(s) && p.stage(s).stage != kStage[s]) return false;
        for (const Io& i : p.vs.inputs)
            if (i.sem == Sem::kGeneric && i.index >= opt.max_vertex_attribs) return false;
        return true;
    }
    bool uniform(const Uniform& u) const {
        const Shape t = shape(u.type);
        if (!name(u.name) || !stages(u.stages) || !u.array || u.cols != t.cols || u.rows != t.rows) return false;
        for (uint32_t s = 0; s < kLinkStages; ++s) // up to the last word of the last column
            if (u.offset[s] != kNoSlot && !within(u.offset[s], (uint64_t{u.array} * u.cols - 1u) * u.col_slots() * 4u + u.words(), p.defaults[s].size()))
                return false;
        const uint32_t last = u.draw_param ? 9u : 0u; // libGL tells these names by their letters
        if (u.builtin && (u.array > opt.max_uniform_vec4s || !within(u.name, last, p.strings.size()))) return false;
        for (uint32_t k = 0; k < last; ++k)
            if (!p.strings[u.name + k]) return false;
        if (u.image != kNoSlot && u.binding != kNoSlot && !within(u.binding, u.array, opt.max_image_units)) return false;
        if (u.sampler != kNoSlot && u.binding != kNoSlot && !within(u.binding, u.array, opt.max_combined_texture_units)) return false;
        return (u.sampler == kNoSlot || within(u.sampler, u.array, p.samplers.size())) && (u.image == kNoSlot || within(u.image, u.array, p.images.size())) &&
               (u.location == kNoSlot || within(u.location, u.array, p.locations.size())) && (u.counter == kNoSlot || u.counter < p.counters.size());
    }
    bool uniforms() const {
        if (p.active_uniforms > p.uniforms.size()) return false;
        for (const Uniform& u : p.uniforms)
            if (!uniform(u) || (u.block != kNoSlot && u.block >= p.blocks.size())) return false;
        for (const Uniform& u : p.buffer_vars)
            if (!uniform(u) || u.block >= p.storage.size()) return false;
        for (const UniformLoc& l : p.locations)
            if (l.uniform < kInactiveUniform && !element(l.uniform, l.element)) return false;
        for (uint32_t s = 0; s < kLinkStages; ++s)
            if (p.defaults[s].size() != size_t{p.uniform_vec4s[s]} * 4u || (p.spare[s] != kNoSlot && p.spare[s] >= p.defaults[s].size())) return false;
        return true;
    }
    bool units() const {
        for (const UniformBlock& b : p.blocks)
            if (!name(b.name) || !stages(b.stages) || !units(b.cbuf, pipe::kMaxCbufs) || (b.binding != kNoSlot && b.binding >= opt.max_uniform_bindings)) return false;
        for (const StorageBlock& b : p.storage)
            if (!name(b.name) || !stages(b.stages) || !units(b.slot, pipe::kMaxStorageBufs) || (b.binding != kNoSlot && b.binding >= opt.max_storage_bindings)) return false;
        for (const StorageBlock& b : p.counters)
            if (!stages(b.stages) || !units(b.slot, pipe::kMaxStorageBufs) || b.binding >= opt.max_counter_bindings) return false;
        for (const ImageUnit& i : p.images)
            if (!element(i.uniform, i.element) || !stages(i.stages) || !units(i.unit, pipe::kMaxImages)) return false;
        for (const SamplerUnit& u : p.samplers) {
            if (!element(u.uniform, u.element) || !stages(u.stages) || !units(u.unit, pipe::kMaxUnits)) return false;
            for (uint32_t s = 0; s < kLinkStages; ++s)
                if ((u.stages >> s & 1u) && p.sampler_lod[s] != kNoSlot && !within((uint64_t{p.sampler_lod[s]} + u.unit[s]) * 4u, 4u, p.defaults[s].size()))
                    return false;
        }
        return true;
    }
    bool attribs() const {
        for (const Attribute& a : p.attribs)
            if (!name(a.name) || !a.array || !within(a.location, a.locs, opt.max_vertex_attribs)) return false;
        for (const AttribHalf& h : p.attrib_halves)
            if (h.location >= opt.max_vertex_attribs || h.input >= opt.max_vertex_attribs) return false;
        return true;
    }
    bool capture() const {
        for (const Captured& c : p.captured)
            if (!name(c.name) || c.buffer > kMaxCaptureBuffers) return false; // gl_NextBuffer counts one further
        for (const CaptureDecl& d : p.capture_decls)
            if (d.buffer >= kMaxCaptureBuffers || !p.capture_stride[d.buffer] || d.stream >= kMaxVertexStreams || !within(d.first, d.count, 4u)) return false;
        return true;
    }
    bool subroutines() const {
        for (const Subroutine& f : p.subroutines)
            if (!name(f.name) || f.stage >= kLinkStages || f.index >= opt.max_subroutines) return false;
        for (const SubUniform& u : p.sub_uniforms)
            if (!name(u.name) || u.stage >= kLinkStages || !u.array || !element(u.uniform, u.array - 1u) || !within(u.location, u.array, opt.max_subroutine_locations) ||
                !u.ncompat || !within(u.compat, u.ncompat, p.sub_compat.size()))
                return false;
        return true;
    }
    bool run() const {
        return !p.strings.empty() && !p.strings.back() && modules() && uniforms() && units() && attribs() && capture() && subroutines() &&
               names(p.frag_outputs) && names(p.io_in) && names(p.io_out) && names(p.inputs) && names(p.outputs);
    }
};

uint32_t version(uint32_t key) {
    const uint32_t v[] = {kFormat, kWireVersion, key};
    return hash(reinterpret_cast<const uint8_t*>(v), sizeof(v), 0x811c9dc5u);
}

} // namespace

bool save(const Program& p, uint32_t key, Vec<uint8_t>& out) {
    out.clear();
    Header h{kMagic, version(key), 0, 0};
    Save a{out};
    a.raw(&h, sizeof(h));
    fields(a, p);
    if (!a.ok) return false;
    h.bytes = static_cast<uint32_t>(out.size()), h.sum = hash(out.data() + sizeof(h), out.size() - sizeof(h), 0x811c9dc5u);
    __builtin_memcpy(out.data(), &h, sizeof(h));
    return true;
}

static bool load_all(const uint8_t* data, size_t n, uint32_t key, const Options& opt, Program& p) {
    Load a{data, n};
    Header h{};
    a.raw(&h, sizeof(h));
    if (!a.ok || h.magic != kMagic || h.version != version(key) || h.bytes < sizeof(h) || h.bytes > n) return false;
    a.left = h.bytes - sizeof(h); // the caller may pass a larger buffer
    if (hash(a.p, a.left, 0x811c9dc5u) != h.sum) return false;
    fields(a, p);
    if (!a.ok || a.left || !Check{p, opt}.run()) return false;
    log_str(p.log, "");
    return true;
}

bool load(const uint8_t* data, size_t n, uint32_t key, const Options& opt, Program& p) {
    return fill(p, [&](Program& made) { return load_all(data, n, key, opt, made); });
}

} // namespace gpu::shader::glsl
