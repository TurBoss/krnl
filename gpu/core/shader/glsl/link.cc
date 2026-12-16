// GLSL program linker: uniform/sampler layout, varying matching, attribute locations, reflection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/internal.h"

namespace gpu::shader::glsl {
namespace {

constexpr uint32_t kMaxAttribLocs = 16, kMaxIoSlots = 32;

struct UniSym {
    const Shader* sh[2] = {nullptr, nullptr};
    uint32_t sym[2] = {kNone, kNone};
    Type type;     // declared type (from the first stage)
    uint32_t size = 0; // active array size
    uint32_t slot[2] = {kNone, kNone}, samp = kNone; // first vec4 slot per stage
    uint8_t comp[2] = {0, 0};                         // first component of a packed scalar or vector
    uint8_t stages = 0;
    const Shader* init_sh = nullptr; // stage whose declaration has the initializer
    uint32_t init_sym = kNone;
};

struct Linker {
    const Shader& vs;
    const Shader& fs;
    Program& p;
    bool ok = true;
    Vec<Use> use[2];
    Vec<uint8_t> fused[2];
    Vec<SymLink> links[2];
    Vec<UniSym> unis;

    Linker(const Shader& v, const Shader& f, Program& out) : vs(v), fs(f), p(out) {}

    const Shader& st(int i) const { return i ? fs : vs; }
    void error(const char* a, const char* b = "", const char* c = "") {
        Str s;
        s << "error: " << a << b << c << '\n';
        log_str(p.log, s.c_str());
        ok = false;
    }
    uint32_t add_str(const char* s) {
        const uint32_t off = static_cast<uint32_t>(p.strings.size());
        while (*s) p.strings.push(*s++);
        p.strings.push(0);
        return off;
    }
    uint32_t find_sym(const Shader& sh, const char* name) const {
        for (uint32_t i = 0; i < sh.syms.size(); ++i)
            if ((sh.syms[i].flags & kSymGlobal) && str_eq(sh.names.str(sh.syms[i].name), name)) return i;
        return kNone;
    }

    uint32_t active_size(const Type& t, const Use& u, uint32_t dflt) const {
        if (!t.arr()) return 0;
        if ((u.flags & kSymDynIndex) || u.max_index < 0) return t.array > 0 ? static_cast<uint32_t>(t.array) : dflt;
        return static_cast<uint32_t>(u.max_index + 1);
    }

    void check_globals();
    void gather_uniforms();
    void layout_uniforms();
    uint32_t pack_uniforms(int s);
    void flatten(const UniSym& u, const Type& t, Str& name, const uint32_t* slot, uint32_t samp, uint32_t n, bool top);
    void defaults(const UniSym& u);
    void varyings();
    void attributes(const AttribBinding* binds, size_t nb);
    void frag_outputs();
    void io_sizes(int s);
    bool lower(int s, Module& m);
    bool run(const AttribBinding* binds, size_t nb);
};

// Uniforms and varyings declared in both stages must agree in type whether used or not (GLSL 1.10 sections 4.3.5, 4.3.6)
void Linker::check_globals() {
    for (uint32_t i = fs.prelude_syms; i < fs.syms.size(); ++i) {
        const Symbol& f = fs.syms[i];
        if (!(f.flags & kSymGlobal) || (f.qual != Qual::kUniform && f.qual != Qual::kVarying)) continue;
        const char* nm = fs.names.str(f.name);
        const uint32_t v = find_sym(vs, nm);
        if (v == kNone || vs.syms[v].qual != f.qual) continue;
        if (!same_struct_types(vs, vs.syms[v].type, fs, f.type))
            error(f.qual == Qual::kUniform ? "uniform '" : "varying '", nm,
                  f.qual == Qual::kUniform ? "' declared with different types in the vertex and fragment shader"
                                           : "' has different types in the vertex and fragment shader");
    }
    // GLSL 1.10 section 7.1: a well-formed vertex shader writes gl_Position (a link error before GLSL 1.40)
    const uint32_t pos = find_sym(vs, "gl_Position");
    if (!vs.es && (pos == kNone || !(use[0][pos].flags & kSymWritten))) error("vertex shader does not write gl_Position");
}

void Linker::gather_uniforms() {
    for (int s = 0; s < 2; ++s) {
        const Shader& sh = st(s);
        for (uint32_t i = 0; i < sh.syms.size(); ++i) {
            const Symbol& sy = sh.syms[i];
            if (sy.qual != Qual::kUniform || !(use[s][i].flags & kSymUsed)) continue;
            const char* nm = sh.names.str(sy.name);
            UniSym* u = nullptr;
            for (UniSym& x : unis) {
                const int o = x.sh[0] ? 0 : 1;
                if (str_eq(x.sh[o]->names.str(x.sh[o]->syms[x.sym[o]].name), nm)) u = &x;
            }
            if (!u) {
                UniSym n;
                n.type = sy.type;
                unis.push(n);
                u = &unis.back();
            } else {
                const int o = u->sh[0] ? 0 : 1;
                const Symbol& other = u->sh[o]->syms[u->sym[o]];
                if (!same_struct_types(*u->sh[o], other.type, sh, sy.type)) continue; // reported by check_globals()
            }
            u->sh[s] = &sh, u->sym[s] = i, u->stages |= static_cast<uint8_t>(1u << s);
        }
    }
    // The initializer of any stage's declaration, used or not, sets the link time value (GLSL 1.20 section 4.3.5)
    for (int s = 0; s < 2; ++s) {
        const Shader& sh = st(s);
        for (uint32_t i = 0; i < sh.syms.size(); ++i) {
            const Symbol& sy = sh.syms[i];
            if (sy.qual != Qual::kUniform || sy.value == kNone) continue;
            const char* nm = sh.names.str(sy.name);
            for (UniSym& u : unis) {
                const int o = u.sh[0] ? 0 : 1;
                if (!str_eq(u.sh[o]->names.str(u.sh[o]->syms[u.sym[o]].name), nm)) continue;
                if (!same_struct_types(*u.sh[o], u.sh[o]->syms[u.sym[o]].type, sh, sy.type)) {
                    error("uniform '", nm, "' declared with different types in the vertex and fragment shader");
                } else if (u.init_sh) {
                    const uint32_t n = comps(sh, sy.type), a = u.init_sh->syms[u.init_sym].value;
                    for (uint32_t k = 0; k < n; ++k)
                        if (u.init_sh->consts[a + k] != sh.consts[sy.value + k]) {
                            error("uniform '", nm, "' initialized differently in the vertex and fragment shader");
                            break;
                        }
                } else {
                    u.init_sh = &sh, u.init_sym = i;
                }
                break;
            }
        }
    }
}

// Active type of u: arrays trimmed to the active size
static Type active_type(const UniSym& u) {
    Type t = u.type;
    if (t.arr()) t.array = static_cast<int32_t>(u.size);
    return t;
}

// Slots of stage s: arrays, matrices, structs and vec4s take whole slots in uniform order, then the
// other scalars and vectors share slots, largest first, each in the fullest slot it fits (best fit).
// Returns the slot count.
uint32_t Linker::pack_uniforms(int s) {
    uint32_t next = 0;
    auto packed = [&](const UniSym& u) {
        const Type& t = u.type;
        return !t.arr() && t.base != Base::kStruct && t.base != Base::kSampler && t.cols == 1 && t.rows < 4;
    };
    for (UniSym& u : unis) {
        if (u.sym[s] == kNone || packed(u)) continue;
        const int o = u.sh[0] ? 0 : 1;
        const uint32_t ns = slots(*u.sh[o], active_type(u));
        if (ns) u.slot[s] = next, next += ns;
    }
    Vec<uint32_t> open[3]; // slots with 1, 2 or 3 free trailing components
    for (uint8_t n = 3; n >= 1; --n)
        for (UniSym& u : unis) {
            if (u.sym[s] == kNone || !packed(u) || u.type.rows != n) continue;
            uint8_t f = n;
            while (f <= 3 && open[f - 1].empty()) ++f;
            if (f <= 3) {
                u.slot[s] = open[f - 1].back();
                open[f - 1].pop();
            } else {
                u.slot[s] = next++, f = 4;
            }
            u.comp[s] = static_cast<uint8_t>(4 - f);
            if (f > n) open[f - n - 1].push(u.slot[s]);
        }
    for (uint32_t f = 1; f <= 3; ++f)
        if (!open[f - 1].empty()) p.spare[s] = open[f - 1].back() * 4 + 4 - f;
    return next;
}

void Linker::layout_uniforms() {
    uint32_t nsamp = 0, ssamp[2] = {0, 0};
    for (UniSym& u : unis) {
        uint32_t size = 0;
        for (int s = 0; s < 2; ++s) {
            if (u.sym[s] == kNone) continue;
            const uint32_t dflt = 1;
            const uint32_t a = active_size(u.type, use[s][u.sym[s]], dflt);
            if (a > size) size = a;
        }
        u.size = size;
        const int o = u.sh[0] ? 0 : 1;
        const uint32_t nsm = samplers(*u.sh[o], active_type(u));
        if (nsm) {
            u.samp = nsamp, nsamp += nsm;
            for (int s = 0; s < 2; ++s)
                if (u.stages & (1u << s)) ssamp[s] += nsm;
        }
    }
    const Options& opt = vs.opt;
    for (int s = 0; s < 2; ++s) {
        const uint32_t n = pack_uniforms(s);
        p.uniform_vec4s[s] = n;
        if (n > opt.max_uniform_vec4s) {
            Str m;
            m << n << " uniform vec4 slots used in the " << (s ? "fragment" : "vertex") << " shader, limit is "
              << opt.max_uniform_vec4s;
            error("too many uniforms: ", m.c_str());
        }
        p.defaults[s].resize(static_cast<size_t>(n) * 4);
    }
    for (UniSym& u : unis)
        for (int s = 0; s < 2; ++s)
            if (u.sym[s] != kNone) links[s][u.sym[s]] = {u.slot[s], u.samp, u.size, u.comp[s]};
    if (ssamp[0] > opt.max_vertex_texture_units || ssamp[1] > opt.max_texture_image_units || nsamp > 32)
        error("too many samplers");
    p.samplers.resize(nsamp);
    for (const UniSym& u : unis) {
        const int o = u.sh[0] ? 0 : 1;
        Str name;
        name << u.sh[o]->names.str(u.sh[o]->syms[u.sym[o]].name);
        flatten(u, active_type(u), name, u.slot, u.samp, u.size, true);
        defaults(u);
    }
}

void Linker::flatten(const UniSym& u, const Type& t, Str& name, const uint32_t* slot, uint32_t samp, uint32_t n, bool top) {
    const int o = u.sh[0] ? 0 : 1;
    const Shader& sh = *u.sh[o];
    const Type e = t.elem();
    const uint32_t cnt = t.arr() ? (top ? n : static_cast<uint32_t>(t.array)) : 1;
    const size_t mark = name.v.size();
    if (e.base == Base::kStruct) {
        for (uint32_t i = 0; i < cnt; ++i) {
            if (t.arr()) name << '[' << i << ']';
            const size_t m2 = name.v.size();
            uint32_t ms[2], mp = samp + i * samplers(sh, e);
            for (int s = 0; s < 2; ++s) ms[s] = slot[s] == kNone ? kNone : slot[s] + i * slots(sh, e);
            const Struct& sd = sh.structs[e.strct];
            for (uint32_t k = 0; k < sd.count; ++k) {
                const Member& mb = sh.members[sd.first + k];
                name << '.' << sh.names.str(mb.name);
                flatten(u, mb.type, name, ms, mp, 0, false);
                for (int s = 0; s < 2; ++s)
                    if (ms[s] != kNone) ms[s] += slots(sh, mb.type);
                mp += samplers(sh, mb.type);
                name.v.resize(m2);
            }
            name.v.resize(mark);
        }
        return;
    }
    Uniform un;
    un.name = add_str(name.c_str());
    un.type = gl_type(e);
    un.array = cnt, un.is_array = t.arr();
    un.cols = e.cols, un.rows = e.rows;
    un.stages = u.stages;
    un.builtin = (sh.syms[u.sym[o]].flags & kSymBuiltin) != 0;
    un.has_init = u.init_sh != nullptr;
    if (e.base == Base::kSampler) {
        un.sampler = samp;
        un.rows = un.cols = 1;
        for (uint32_t i = 0; i < cnt; ++i)
            if (samp + i < p.samplers.size())
                p.samplers[samp + i] = {static_cast<uint32_t>(p.uniforms.size()), i, samp_target(e.samp), u.stages};
    } else {
        for (int s = 0; s < 2; ++s)
            if (slot[s] != kNone) un.offset[s] = slot[s] * 4 + (top ? u.comp[s] : 0u);
    }
    p.uniforms.push(un);
}

void Linker::defaults(const UniSym& u) {
    if (!u.init_sh) return;
    const Shader& sh = *u.init_sh;
    const Symbol& sy = sh.syms[u.init_sym];
    Vec<SlotDesc> sl;
    slot_list(sh, sy.type, sl);
    const uint32_t ns = slots(sh, active_type(u));
    for (int s = 0; s < 2; ++s) {
        if (u.slot[s] == kNone) continue;
        const uint32_t base = u.slot[s] * 4 + u.comp[s];
        for (uint32_t k = 0; k < sl.size() && k < ns; ++k)
            for (uint8_t c = 0; c < sl[k].n; ++c) p.defaults[s][base + k * 4 + c] = sh.consts[sy.value + sl[k].comp + c];
    }
}

void Linker::varyings() {
    uint32_t next = 0;
    for (uint32_t i = 0; i < fs.syms.size(); ++i) {
        const Symbol& f = fs.syms[i];
        if (f.qual != Qual::kVarying || f.bi != Bi::kNone || !(use[1][i].flags & kSymUsed)) continue;
        const char* nm = fs.names.str(f.name);
        const uint32_t v = find_sym(vs, nm);
        if (v == kNone && (vs.flags & kShFixedFunction)) continue; // undefined with fixed-function vertex processing
        if (v == kNone || vs.syms[v].qual != Qual::kVarying) {
            error("fragment shader varying '", nm, "' is not declared in the vertex shader");
            continue;
        }
        if (vs.syms[v].type != f.type) continue; // reported by check_globals()
        // GLSL 1.10 section 4.3.6: varyings the fragment shader reads must be written by the vertex shader
        if (!(use[0][v].flags & kSymWritten)) error("fragment shader varying '", nm, "' is not written by the vertex shader");
        const bool vs_inv = (vs.syms[v].flags & kSymInvariant) || (vs.flags & kShInvariantAll);
        if (!vs.es && vs.version >= 120 && vs_inv != ((f.flags & kSymInvariant) != 0))
            error("varying '", nm, "' has mismatched invariant qualifiers");
        const uint32_t n = slots(fs, f.type);
        links[1][i].slot = links[0][v].slot = next;
        links[1][i].size = links[0][v].size = f.type.arr() ? static_cast<uint32_t>(f.type.array) : 0;
        next += n;
    }
    p.varying_vec4s = next;
    uint32_t tc = 0;
    for (int s = 0; s < 2; ++s)
        for (uint32_t i = 0; i < st(s).prelude_syms; ++i)
            if (st(s).syms[i].bi == Bi::kTexCoord && links[s][i].size > tc) tc = links[s][i].size;
    if (next + tc > vs.opt.max_varying_vec4s) error("too many varyings");
}

void Linker::io_sizes(int s) {
    const Shader& sh = st(s);
    for (uint32_t i = 0; i < sh.syms.size(); ++i) {
        const Symbol& sy = sh.syms[i];
        if (!sy.type.arr() || !(use[s][i].flags & kSymUsed)) continue;
        if (sy.bi == Bi::kTexCoord) links[s][i].size = active_size(sy.type, use[s][i], sh.opt.max_texture_coords);
        else if (sy.bi == Bi::kFragData) links[s][i].size = active_size(sy.type, use[s][i], sh.opt.max_draw_buffers);
        else if (sy.type.array < 0 && sy.qual != Qual::kUniform) links[s][i].size = active_size(sy.type, use[s][i], 1);
    }
}

void Linker::attributes(const AttribBinding* binds, size_t nb) {
    uint32_t used = 0;
    struct Pending {
        uint32_t sym, locs;
    };
    Vec<Pending> autos;
    auto take = [&](uint32_t sym, uint32_t loc, uint32_t locs) {
        const char* nm = vs.names.str(vs.syms[sym].name);
        if (loc >= kMaxAttribLocs || loc + locs > kMaxAttribLocs || loc + locs > vs.opt.max_vertex_attribs) {
            error("attribute '", nm, "' location out of range");
            return;
        }
        // Aliased locations are allowed (GL 2.1 section 2.15.3); automatic locations avoid every taken one
        used |= ((1u << locs) - 1) << loc;
        links[0][sym].slot = loc;
        Attribute a;
        a.name = add_str(nm), a.type = gl_type(vs.syms[sym].type), a.location = static_cast<uint8_t>(loc);
        a.locs = static_cast<uint8_t>(locs), a.builtin = vs.syms[sym].bi == Bi::kAttrib;
        p.attribs.push(a);
    };
    for (uint32_t i = 0; i < vs.syms.size(); ++i) {
        const Symbol& s = vs.syms[i];
        if (!(use[0][i].flags & kSymUsed)) continue;
        if (s.bi == Bi::kAttrib) take(i, s.loc, 1);
    }
    // layout(location) takes precedence over glBindAttribLocation (ARB_explicit_attrib_location, section 2.11.3)
    for (uint32_t i = 0; i < vs.syms.size(); ++i) {
        const Symbol& s = vs.syms[i];
        if (s.qual == Qual::kAttribute && s.bi != Bi::kAttrib && s.loc != kNone && (use[0][i].flags & kSymUsed))
            take(i, s.loc, s.type.cols);
    }
    for (uint32_t i = 0; i < vs.syms.size(); ++i) {
        const Symbol& s = vs.syms[i];
        if (s.qual != Qual::kAttribute || s.bi == Bi::kAttrib || s.loc != kNone || !(use[0][i].flags & kSymUsed)) continue;
        const char* nm = vs.names.str(s.name);
        uint32_t loc = kNone;
        for (size_t b = 0; b < nb; ++b)
            if (binds[b].name && str_eq(binds[b].name, nm)) loc = binds[b].location;
        if (loc != kNone) take(i, loc, s.type.cols);
        else autos.push({i, s.type.cols});
    }
    for (const Pending& a : autos) {
        uint32_t loc = 0;
        const uint32_t bits = (1u << a.locs) - 1;
        while (loc + a.locs <= kMaxAttribLocs && (used & (bits << loc))) ++loc;
        if (loc + a.locs > kMaxAttribLocs) {
            error("too many vertex attributes");
            return;
        }
        take(a.sym, loc, a.locs);
    }
}

// User-defined fragment outputs: layout(location, index) or the lowest free locations (ARB_explicit_attrib_location 3.9.2)
void Linker::frag_outputs() {
    const uint32_t maxdb = fs.opt.max_draw_buffers < 32 ? fs.opt.max_draw_buffers : 32;
    uint32_t used = 0, n = 0;
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < fs.syms.size(); ++i) {
            const Symbol& s = fs.syms[i];
            if (s.qual != Qual::kFragOut || !(use[1][i].flags & kSymUsed) || (s.loc != kNone) != (pass == 0)) continue;
            const char* nm = fs.names.str(s.name);
            uint32_t locs = !s.type.arr() ? 1u : s.type.array > 0 ? static_cast<uint32_t>(s.type.array) : links[1][i].size;
            if (!locs) locs = 1;
            n += locs;
            uint32_t loc = s.loc;
            if (loc == kNone) {
                loc = 0;
                while (loc + locs <= maxdb && (used & (((1ull << locs) - 1) << loc))) ++loc;
            }
            if (s.index > 0) { // no dual-source blending: MAX_DUAL_SOURCE_DRAW_BUFFERS is 0
                error("fragment output '", nm, "' uses index 1 without dual-source blending");
                continue;
            }
            if (loc >= maxdb || locs > maxdb - loc) {
                error("fragment output '", nm, s.loc != kNone ? "' location out of range" : "' does not fit the free draw buffers");
                continue;
            }
            const uint32_t bits = static_cast<uint32_t>(((1ull << locs) - 1) << loc);
            if (used & bits) error("fragment output '", nm, "' shares its location and index with another output");
            used |= bits;
            links[1][i].slot = loc;
        }
    if (n > maxdb) error("more active fragment outputs than draw buffers");
}

bool Linker::lower(int s, Module& m) {
    Vec<uint8_t> targets;
    for (const SamplerUnit& u : p.samplers) targets.push(static_cast<uint8_t>(u.target));
    LowerIn in{&st(s), links[s].data(), p.uniform_vec4s[s], targets.data(), static_cast<uint32_t>(targets.size()), &p.log};
    if (!lower_shader(in, m)) return false;
    optimize(m);
    if (m.outputs.size() > kMaxIoSlots || m.inputs.size() > kMaxIoSlots) {
        error(s ? "fragment" : "vertex", " shader exceeds the 32 input/output slot limit");
        return false;
    }
    const char* err = nullptr;
    if (!validate(m, &err)) {
        error("internal error: generated IR does not validate: ", err ? err : "?");
        return false;
    }
    return true;
}

bool Linker::run(const AttribBinding* binds, size_t nb) {
    if (!vs.ok || !fs.ok) {
        error("cannot link shaders that failed to compile");
        return false;
    }
    if (vs.stage != Stage::kVertex || fs.stage != Stage::kFragment) {
        error("link requires one vertex and one fragment shader");
        return false;
    }
    if (vs.es != fs.es) {
        error("cannot link GLSL ES and desktop GLSL shaders");
        return false;
    }
    for (int s = 0; s < 2; ++s) {
        if (st(s).main == kNone || st(s).fns[st(s).main].body == kNone) {
            error(s ? "fragment" : "vertex", " shader has no main() function");
            return false;
        }
        collect_uses(st(s), use[s], fused[s]);
        links[s].resize(st(s).syms.size());
    }
    // gl_ClipVertex needs all clip planes
    const uint32_t cv = find_sym(vs, "gl_ClipVertex");
    if (cv != kNone && (use[0][cv].flags & kSymWritten)) {
        p.flags |= kPrgClipVertex;
        const uint32_t cp = find_sym(vs, "gl_ClipPlane");
        if (cp != kNone) use[0][cp].flags |= kSymUsed | kSymDynIndex;
    }
    const uint32_t ps = find_sym(vs, "gl_PointSize");
    if (ps != kNone && (use[0][ps].flags & kSymWritten)) p.flags |= kPrgPointSize;
    if (fs.flags & kShDiscard) p.flags |= kPrgDiscard;
    if (fs.flags & kShFragDepth) p.flags |= kPrgFragDepth;
    if (fs.flags & kShFragData) p.flags |= kPrgFragData;
    check_globals();
    gather_uniforms();
    layout_uniforms();
    io_sizes(0), io_sizes(1);
    varyings();
    attributes(binds, nb);
    frag_outputs();
    if (!ok) return false;
    if (!lower(0, p.vs) || !lower(1, p.fs)) {
        ok = false;
        return false;
    }
    for (const Io& o : p.fs.outputs)
        if (o.sem == Sem::kColor) p.color_outputs |= 1u << o.index;
    return ok && !p.strings.failed() && !p.uniforms.failed() && !p.attribs.failed();
}

} // namespace

bool link(const Shader& vs, const Shader& fs, const AttribBinding* binds, size_t nbinds, Program& out) {
    // Field-wise reset avoids a memset of a large temporary in freestanding builds
    Module* mods[2] = {&out.vs, &out.fs};
    for (Module* m : mods) {
        m->stage = Stage::kVertex, m->early_depth = false, m->color0_all = false, m->temps = 0;
        m->inputs.reset(), m->outputs.reset(), m->cbufs.reset(), m->samplers.reset(), m->arrays.reset();
        m->imm.reset(), m->code.reset();
    }
    out.ok = false, out.varying_vec4s = out.color_outputs = out.flags = 0;
    out.strings.reset(), out.uniforms.reset(), out.samplers.reset(), out.attribs.reset();
    for (int s = 0; s < 2; ++s) out.uniform_vec4s[s] = 0, out.spare[s] = kNoSlot, out.defaults[s].reset();
    out.log.reset();
    Linker l(vs, fs, out);
    out.ok = l.run(binds, nbinds);
    if (out.strings.empty()) out.strings.push(0);
    log_str(out.log, "");
    return out.ok;
}

bool find_uniform(const Program& p, const char* name, size_t len, uint32_t& uniform, uint32_t& element) {
    for (uint32_t i = 0; i < p.uniforms.size(); ++i)
        if (str_eqn(name, len, p.str(p.uniforms[i].name))) {
            uniform = i, element = 0;
            return true;
        }
    if (!len || name[len - 1] != ']') return false;
    size_t lb = len - 1;
    while (lb > 0 && name[lb] != '[') --lb;
    if (name[lb] != '[' || lb + 2 > len - 1) return false;
    uint32_t idx = 0;
    for (size_t k = lb + 1; k < len - 1; ++k) {
        if (name[k] < '0' || name[k] > '9' || idx > 100000000u) return false;
        idx = idx * 10 + static_cast<uint32_t>(name[k] - '0');
    }
    for (uint32_t i = 0; i < p.uniforms.size(); ++i) {
        const Uniform& u = p.uniforms[i];
        if (u.is_array && idx < u.array && str_eqn(name, lb, p.str(u.name))) {
            uniform = i, element = idx;
            return true;
        }
    }
    return false;
}

int32_t find_attrib(const Program& p, const char* name, size_t len) {
    for (const Attribute& a : p.attribs)
        if (str_eqn(name, len, p.str(a.name))) return a.location;
    return -1;
}

} // namespace gpu::shader::glsl
