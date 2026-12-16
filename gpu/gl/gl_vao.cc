// Vertex array objects and instanced draws (ARB/APPLE_vertex_array_object, ARB_draw_instanced, ARB_instanced_arrays)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The bound object's state lives in GlContext, where the array commands and draws use it; a bind exchanges it.

#include "gl/gl_int.h"

namespace glint {

namespace {

GlVao* find_vao(GlContext& g, uint32_t id) { return id && id <= g.vaos.count ? g.vaos[id - 1u] : nullptr; }

void save(const GlContext& g, GlArrayState& s) {
    s.arrays = g;
    for (size_t i = 0; i < kMaxTexUnits; ++i) s.tex[i] = g.tex_units[i];
    for (size_t i = 0; i < gpu::pipe::kMaxAttribs; ++i) s.attribs[i] = g.attribs[i];
    s.ibo = g.bound_ibo;
}

void load(GlContext& g, const GlArrayState& s) {
    static_cast<GlClientArrays&>(g) = s.arrays;
    for (size_t i = 0; i < kMaxTexUnits; ++i) static_cast<GlTexCoordArray&>(g.tex_units[i]) = s.tex[i];
    for (size_t i = 0; i < gpu::pipe::kMaxAttribs; ++i) g.attribs[i] = s.attribs[i];
    g.bound_ibo = s.ibo;
}

bool uses(const GlArrayState& s, uint32_t buf) {
    const GlClientArrays& a = s.arrays;
    bool used = s.ibo == buf || a.va_pos_vbo == buf || a.va_col_vbo == buf || a.va_norm_vbo == buf || a.va_sec_vbo == buf ||
                a.va_fog_vbo == buf || a.va_edge_vbo == buf || a.va_idx_vbo == buf;
    for (size_t i = 0; i < kMaxTexUnits; ++i) used |= s.tex[i].va_uv_vbo == buf;
    for (size_t i = 0; i < gpu::pipe::kMaxAttribs; ++i) used |= s.attribs[i].vbo == buf;
    return used;
}

// The first bind of an object selects the ARB or APPLE rules
bool bind_vao(GlContext& g, uint32_t id, bool arb = true) {
    if (id == g.bound_vao) return true;
    if (!g.vao_default && !(g.vao_default = static_cast<GlArrayState*>(usr::malloc(sizeof(GlArrayState)))))
        return set_err(GL_OUT_OF_MEMORY), false;
    GlVao* to = find_vao(g, id);
    GlVao* from = find_vao(g, g.bound_vao);
    save(g, from ? from->state : *g.vao_default);
    load(g, to ? to->state : *g.vao_default);
    g.bound_vao = id;
    if (to && !to->created) to->created = true, to->arb = arb;
    return true;
}

GlVao* new_vao(GlContext& g, uint32_t id) {
    if (id > g.vaos.count && !g.vaos.resize(id)) return set_err(GL_OUT_OF_MEMORY), nullptr;
    auto* v = static_cast<GlVao*>(usr::malloc(sizeof(GlVao)));
    if (!v) return set_err(GL_OUT_OF_MEMORY), nullptr;
    __builtin_memset(static_cast<void*>(v), 0, sizeof(GlVao));
    arrays_init(v->state.arrays, v->state.tex, v->state.attribs);
    return g.vaos[id - 1u] = v;
}

void gen_vaos(GLsizei n, GLuint* ids) {
    if (begin_reject()) return;
    if (n < 0) return set_err(GL_INVALID_VALUE);
    GlContext& g = ctx();
    uint32_t id = 1;
    for (GLsizei i = 0; ids && i < n; ++i) {
        while (find_vao(g, id)) ++id;
        if (!new_vao(g, id)) return;
        ids[i] = id;
    }
}

// Draws without a pipe or in selection and feedback mode, and display lists: one draw per instance
template <class F> void per_instance(GLsizei n, const F& draw) {
    for (GLsizei i = 0; i < n; ++i) draw();
}

bool pipe_draws(const GlContext& g) { return !g.rec_list_id && !fb_mode() && (glsl_active() || ff_pipe_active()); }

} // namespace

void arrays_init(GlClientArrays& a, GlTexCoordArray* tex, GlVertexAttrib* attribs) {
    a = GlClientArrays{};
    a.va_pos_sz = a.va_col_sz = 4, a.va_sec_sz = 3;
    a.va_pos_type = a.va_col_type = a.va_norm_type = a.va_sec_type = a.va_fog_type = a.va_idx_type = GL_FLOAT;
    for (size_t i = 0; tex && i < kMaxTexUnits; ++i) tex[i] = GlTexCoordArray{}, tex[i].va_uv_sz = 4, tex[i].va_uv_type = GL_FLOAT;
    for (size_t i = 0; i < gpu::pipe::kMaxAttribs; ++i) attribs[i] = GlVertexAttrib{}, attribs[i].size = 4, attribs[i].type = GL_FLOAT;
}

void vao_release() {
    GlContext& g = ctx();
    for (size_t i = 0; i < g.vaos.count; ++i) usr::free(g.vaos[i]);
    g.vaos.release();
    usr::free(g.vao_default);
    g.vao_default = nullptr, g.bound_vao = 0u;
}

// Frees deleted buffers that no array state and no texture uses any more
void sweep_buffers() {
    GlContext& g = ctx();
    if (!g.deleted_bufs) return;
    g.buffers.each([&](uint32_t id, const GlBuffer& b) {
        if (b.deleted && !buffer_in_vao(id) && !buffer_in_texture(id)) buffer_free(id), --g.deleted_bufs;
    });
}

// Array objects other than the bound one keep a deleted buffer alive (GL 3.0 appendix D.1.2)
bool buffer_in_vao(uint32_t id) {
    const GlContext& g = ctx();
    for (size_t i = 0; i < g.vaos.count; ++i)
        if (g.vaos[i] && i + 1u != g.bound_vao && uses(g.vaos[i]->state, id)) return true;
    return g.bound_vao && g.vao_default && uses(*g.vao_default, id);
}

// Array objects take their arrays from buffers, those of APPLE_vertex_array_object also from client memory
bool array_args(uint32_t types, GLint min_size, GLint max_size, bool bgra, GLint size, GLenum type, GLsizei stride, const void* ptr) {
    GlContext& g = ctx();
    bgra = bgra && size == GL_BGRA;
    if ((!bgra && (size < min_size || size > max_size)) || stride < 0) return set_err(GL_INVALID_VALUE), false;
    if (type < GL_BYTE || type > GL_FIXED || !(types >> (type - GL_BYTE) & 1u)) return set_err(GL_INVALID_ENUM), false;
    if (bgra && type != GL_UNSIGNED_BYTE) return set_err(GL_INVALID_OPERATION), false; // EXT_vertex_array_bgra
    const GlVao* v = find_vao(g, g.bound_vao);
    if (v && v->arb && !g.bound_vbo && ptr) return set_err(GL_INVALID_OPERATION), false;
    return true;
}

bool vao_is_apple() {
    GlContext& g = ctx();
    const GlVao* v = find_vao(g, g.bound_vao);
    return v && !v->arb;
}

// Client attribute group: binds the saved object again; a deleted one comes back only under the APPLE rules
bool vao_restore(uint32_t id, bool apple) {
    GlContext& g = ctx();
    if (id && !find_vao(g, id) && (!apple || !new_vao(g, id))) return false;
    return bind_vao(g, id, !apple);
}

} // namespace glint

using namespace glint;

extern "C" {

void glGenVertexArrays(GLsizei n, GLuint* arrays) { gen_vaos(n, arrays); }
void glGenVertexArraysAPPLE(GLsizei n, GLuint* arrays) { gen_vaos(n, arrays); }

void glBindVertexArray(GLuint array) {
    if (begin_reject()) return;
    GlContext& g = ctx();
    if (array && !find_vao(g, array)) return set_err(GL_INVALID_OPERATION); // names come from glGenVertexArrays
    bind_vao(g, array);
}

void glBindVertexArrayAPPLE(GLuint array) {
    if (begin_reject()) return;
    GlContext& g = ctx();
    if (array && !find_vao(g, array) && !new_vao(g, array)) return;
    bind_vao(g, array, false);
}

void glDeleteVertexArrays(GLsizei n, const GLuint* arrays) {
    if (begin_reject()) return;
    if (n < 0) return set_err(GL_INVALID_VALUE);
    GlContext& g = ctx();
    for (GLsizei i = 0; arrays && i < n; ++i) {
        GlVao* v = find_vao(g, arrays[i]);
        if (!v) continue;
        if (g.bound_vao == arrays[i]) bind_vao(g, 0u);
        usr::free(v);
        g.vaos[arrays[i] - 1u] = nullptr;
    }
    sweep_buffers();
}

GLboolean glIsVertexArray(GLuint array) {
    if (begin_reject()) return GL_FALSE;
    const GlVao* v = find_vao(ctx(), array);
    return v && v->created ? GL_TRUE : GL_FALSE;
}

void glVertexAttribDivisor(GLuint index, GLuint divisor) {
    if (begin_reject()) return;
    if (index >= gpu::pipe::kMaxAttribs) return set_err(GL_INVALID_VALUE);
    ctx().attribs[index].divisor = divisor;
}

void glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instances) {
    if (ctx().rec_list_id) return set_err(GL_INVALID_OPERATION); // not allowed in display lists (GL_ARB_draw_instanced)
    if (instances < 0) return set_err(GL_INVALID_VALUE);
    GlContext& g = ctx();
    if (!pipe_draws(g)) return per_instance(instances, [=] { glDrawArrays(mode, first, count); });
    if (mode > last_draw_mode()) return set_err(GL_INVALID_ENUM);
    if (g.in_begin || (g.core && draw_invalid())) return set_err(GL_INVALID_OPERATION);
    if (xfb_mode_ok(mode) && fb_draw_ok()) glsl_draw_arrays(mode, first, count, static_cast<uint32_t>(instances));
}

void glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const GLvoid* indices, GLsizei instances) {
    if (ctx().rec_list_id) return set_err(GL_INVALID_OPERATION);
    if (instances < 0) return set_err(GL_INVALID_VALUE);
    GlContext& g = ctx();
    if (!pipe_draws(g)) return per_instance(instances, [=] { glDrawElements(mode, count, type, indices); });
    if (mode > last_draw_mode()) return set_err(GL_INVALID_ENUM);
    if (g.in_begin || (g.core && (draw_invalid() || !g.bound_ibo))) return set_err(GL_INVALID_OPERATION);
    if (xfb_mode_ok(mode) && fb_draw_ok()) glsl_draw_elements(mode, count, type, indices, static_cast<uint32_t>(instances));
}

} // extern "C"
