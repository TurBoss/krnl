// Transform feedback (GL 3.0 section 2.15, GL_EXT_transform_feedback): buffer bindings and primitive queries
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gl/gl_int.h"

namespace glint {

bool xfb_ok() { return ctx().glsl && (ctx().pipe_caps.features & abi::kPipeFeatStreamOut); }

uint32_t* query_slot(GLenum target, uint32_t stream) {
    GlContext& g = ctx();
    const uint32_t t = query_target(target);
    if (t != kNoQueryTarget) return &g.active_query[t];
    if (!xfb_ok()) return nullptr;
    return target == GL_PRIMITIVES_GENERATED ? &g.xfb.query[0][stream]
         : target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN ? &g.xfb.query[1][stream] : nullptr;
}

uint64_t xfb_count(GLenum target, uint32_t stream) {
    glsl_imm_flush(); // counted when drawn
    if (stream) return 0u; // only of geometry shaders
    const GlXfb& x = ctx().xfb;
    return target == GL_PRIMITIVES_GENERATED ? x.generated : x.written;
}

namespace {
template <class F> void each_count(F&& f) {
    GlContext& g = ctx();
    for (uint32_t i = 0; i < g.xfb_counts.count; ++i)
        if (g.xfb_counts[i].allocated) f(g.xfb_counts[i]);
}

void count_drop(GlXfbCount& c) {
    if (!c.object && !c.query) c.allocated = false;
}


void object_restart(uint32_t name) {
    each_count([=](GlXfbCount& c) { if (c.object == name + 1u) c.object = 0u, count_drop(c); });
}

bool count_result(GlXfbCount& c, bool wait) {
    if (c.ready) return true;
    const QueryPoll p = query_poll(kCountQuery + static_cast<uint32_t>(&c - &ctx().xfb_counts[0]), wait, c.value);
    return c.ready = p != QueryPoll::kPending;
}

// Index of the open count of a vertex stream, opened when there is none
bool count_open(uint32_t stream, uint32_t& i) {
    GlContext& g = ctx();
    if (g.xfb.count[stream]) return i = g.xfb.count[stream] - 1u, true;
    for (i = 0; i < g.xfb_counts.count && g.xfb_counts[i].allocated;) ++i;
    if (i == g.xfb_counts.count && !g.xfb_counts.resize(i + 1u)) return set_err(GL_OUT_OF_MEMORY), false;
    g.xfb_counts[i] = GlXfbCount{true, false, false, g.xfb.object + 1u, g.xfb.query[1][stream], 0u, stream};
    g.xfb.count[stream] = i + 1u;
    return true;
}
} // namespace

bool xfb_query_result(uint32_t id, bool wait, uint64_t& v) {
    bool all = true;
    uint64_t n = 0;
    each_count([&](GlXfbCount& c) { if (c.query == id) all = count_result(c, wait) && all, n += c.value; });
    if (all) v += n;
    return all;
}

void xfb_query_drop(uint32_t id) {
    each_count([=](GlXfbCount& c) { if (c.query == id) c.query = 0u, count_drop(c); });
}

uint64_t xfb_verts(const GlXfbObject& o, uint32_t name, uint32_t stream) {
    uint64_t n = 0;
    each_count([&](GlXfbCount& c) { if (c.object == name + 1u && c.stream == stream && count_result(c, true)) n += c.value; });
    return (stream ? 0u : o.verts) + n * (o.mode == GL_POINTS ? 1u : o.mode == GL_LINES ? 2u : 3u);
}

GlXfbObject* xfb_object(GLuint name) {
    GlContext& g = ctx();
    if (name == g.xfb.object) return &g.xfb;
    if (!name) return &g.xfb_default;
    GlXfbObject* o = name <= g.xfb_objects.count ? &g.xfb_objects[name - 1u] : nullptr;
    return o && o->created ? o : (set_err(GL_INVALID_OPERATION), nullptr);
}

namespace {
template <class F> bool other_object(F&& f) {
    GlContext& g = ctx();
    if (g.xfb.object && f(g.xfb_default)) return true;
    for (uint32_t i = 0; i < g.xfb_objects.count; ++i)
        if (g.xfb_objects[i].allocated && i + 1u != g.xfb.object && f(g.xfb_objects[i])) return true;
    return false;
}
} // namespace

bool xfb_uses_buffer(uint32_t id) {
    return other_object([=](const GlXfbObject& o) {
        for (const GlXfbBinding& b : o.bind)
            if (b.buf == id) return true;
        return false;
    });
}

bool xfb_uses_program(GLuint prog) {
    auto uses = [=](const GlXfbObject& o) {
        for (GLuint p : o.prog)
            if (o.active && p == prog) return true;
        return false;
    };
    return uses(ctx().xfb) || other_object(uses);
}

void xfb_release() {
    ctx().xfb_objects.release();
    ctx().xfb_counts.release();
}

// Primitive modes allowed while transform feedback records (GL 3.0 table 2.14); its buffers must not be mapped
bool xfb_mode_ok(GLenum mode) {
    GlContext& g = ctx();
    const GlXfb& x = g.xfb;
    if (!x.recording() && !prims_unknown() && mode != GL_PATCHES) return true;
    const GLenum out = glsl_draw_class(mode);
    bool ok = out != kNoDrawClass && (!x.recording() || x.mode == out);
    const uint32_t used = x.recording() ? glsl_capture_buffers() : 0u;
    for (uint32_t i = 0; ok && used >> i; ++i) {
        const GlBuffer* b = !(used >> i & 1u) ? nullptr : find_buf(g, x.bind[i].buf);
        ok = !b || !b->locked();
    }
    if (!ok) set_err(GL_INVALID_OPERATION);
    return ok;
}

size_t xfb_room(const GlXfbBinding& b) {
    const GlBuffer* bo = find_buf(ctx(), b.buf);
    const size_t size = bo && bo->ptr && bo->size > b.off ? bo->size - b.off : 0u;
    return b.size && b.size < size ? b.size : size;
}

void prim_queries(bool on) {
    GlContext& g = ctx();
    auto cmd = [&](uint32_t id, abi::PipeQueryType t, uint32_t stream, bool resume) {
        if (on) query_cmd(abi::GpuCmdOp::kPipeQueryBegin, id, static_cast<uint32_t>(t) | stream << 8, resume ? abi::kPipeQueryResume : 0u);
        else query_cmd(abi::GpuCmdOp::kPipeQueryEnd, id);
    };
    uint32_t written = g.xfb.recording() ? 1u : 0u; // streams with buffers, and the first
    for (uint32_t b = 0, used = written ? glsl_capture_buffers() : 0u; used >> b; ++b)
        if (used >> b & 1u) written |= 1u << glsl_capture_stream(b);
    for (uint32_t s = 0; s < kMaxStreams; ++s) {
        if (GlQuery* q = find_query(g, g.xfb.query[0][s])) {
            cmd(g.xfb.query[0][s], abi::PipeQueryType::kPrimsGenerated, s, q->gpu_part);
            q->on_server = q->gpu_part = true;
        }
        uint32_t i;
        if (!(written >> s & 1u) || !count_open(s, i)) continue;
        GlXfbCount& c = g.xfb_counts[i];
        cmd(kCountQuery + i, abi::PipeQueryType::kPrimsWritten, s, c.used);
        c.used = true, c.ready = false;
        if (GlQuery* q = find_query(g, c.query)) q->gpu_part = true;
    }
}

void xfb_buffer_deleted(uint32_t id) {
    GlXfb& x = ctx().xfb;
    if (x.bound == id) x.bound = 0u;
    for (GlXfbBinding& b : x.bind)
        if (b.buf == id) b = {};
}

// glGet{Integer,Boolean}IndexedvEXT of the binding points; false when target is none of their states
bool xfb_indexed(GLenum target, GLuint index, GLint64& v) {
    if (target != GL_TRANSFORM_FEEDBACK_BUFFER_BINDING && target != GL_TRANSFORM_FEEDBACK_BUFFER_START &&
        target != GL_TRANSFORM_FEEDBACK_BUFFER_SIZE)
        return false;
    if (!xfb_ok()) return false;
    if (index >= abi::kPipeMaxStreamBuffers) return set_err(GL_INVALID_VALUE), true;
    const GlXfbBinding& b = ctx().xfb.bind[index];
    v = static_cast<GLint64>(target == GL_TRANSFORM_FEEDBACK_BUFFER_BINDING ? b.buf
                           : target == GL_TRANSFORM_FEEDBACK_BUFFER_START ? b.off : b.size);
    return true;
}

namespace {

// Checks shared by the glBindBuffer{Base,Offset,Range} calls; binds the general binding point too
GlBuffer* bind_point(GLenum target, GLuint index, GLuint buffer, GlXfbBinding*& b) {
    GlContext& g = ctx();
    if (begin_reject()) return nullptr;
    if (target != GL_TRANSFORM_FEEDBACK_BUFFER || !xfb_ok()) return set_err(GL_INVALID_ENUM), nullptr;
    if (g.xfb.active) return set_err(GL_INVALID_OPERATION), nullptr; // also while paused
    if (index >= abi::kPipeMaxStreamBuffers) return set_err(GL_INVALID_VALUE), nullptr;
    b = &g.xfb.bind[index];
    if (!buffer) return *b = {}, g.xfb.bound = 0u, nullptr;
    const ErrScope err;
    glBindBuffer(target, buffer);
    return err.ok() ? find_buf(g, buffer) : nullptr;
}

bool words(GLintptr v) { return v >= 0 && !(v & 3); }

} // namespace

} // namespace glint

using namespace glint;

extern "C" {

void glBindBufferBase(GLenum target, GLuint index, GLuint buffer) {
    if (BufSlots s; buf_slots(target, s) && !begin_reject()) return ubo_bind(target, index, buffer, 0, 0);
    GlXfbBinding* b;
    if (bind_point(target, index, buffer, b)) *b = {buffer, 0u, 0u};
}

void glBindBufferOffsetEXT(GLenum target, GLuint index, GLuint buffer, GLintptr offset) {
    if (begin_reject()) return;
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER && buffer && !words(offset)) return set_err(GL_INVALID_VALUE);
    GlXfbBinding* b;
    if (bind_point(target, index, buffer, b)) *b = {buffer, static_cast<size_t>(offset), 0u}; // to its current end
}

void glBindBufferRange(GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size) {
    if (BufSlots s; buf_slots(target, s) && !begin_reject()) {
        if (buffer && (offset < 0 || size <= 0 || (offset & static_cast<GLintptr>(s.align - 1u)))) return set_err(GL_INVALID_VALUE);
        return ubo_bind(target, index, buffer, offset, size);
    }
    if (begin_reject()) return;
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER && buffer && (!words(offset) || !words(size) || !size)) return set_err(GL_INVALID_VALUE);
    GlXfbBinding* b;
    if (bind_point(target, index, buffer, b)) *b = {buffer, static_cast<size_t>(offset), static_cast<size_t>(size)};
}

void glBeginTransformFeedback(GLenum mode) {
    if (gl_compile([=] { glBeginTransformFeedback(mode); })) return;
    GlContext& g = ctx();
    if (!xfb_ok()) return set_err(GL_INVALID_OPERATION);
    if (mode != GL_POINTS && mode != GL_LINES && mode != GL_TRIANGLES) return set_err(GL_INVALID_ENUM);
    const uint32_t used = glsl_capture_buffers();
    if (g.xfb.active || !used) return set_err(GL_INVALID_OPERATION);
    for (uint32_t i = 0; used >> i; ++i)
        if ((used >> i & 1u) && !find_buf(g, g.xfb.bind[i].buf)) return set_err(GL_INVALID_OPERATION);
    glsl_imm_flush(), flush_tris(); // earlier primitives are not recorded
    object_restart(g.xfb.object), xfb_count_close();
    if (g.xfb.appends == g.xfb.object + 1u) g.xfb.appends = 0u;
    glsl_programs_used(g.xfb.prog);
    for (GLuint p : g.xfb.prog)
        if (p) glsl_prog_ref(p, true);
    g.xfb.active = true, g.xfb.paused = g.xfb.started = false, g.xfb.mode = mode, g.xfb.verts = 0u;
}

void glEndTransformFeedback() {
    if (gl_compile([] { glEndTransformFeedback(); })) return;
    GlContext& g = ctx();
    if (!g.xfb.active) return set_err(GL_INVALID_OPERATION);
    glsl_imm_flush(), flush_tris();
    xfb_count_close();
    g.xfb.active = g.xfb.paused = false, g.xfb.ended = true;
    for (GLuint& p : g.xfb.prog)
        if (const GLuint old = p) p = 0u, glsl_prog_ref(old, false);
}

// GL_ARB_transform_feedback2
void glGenTransformFeedbacks(GLsizei n, GLuint* ids) {
    if (begin_reject()) return;
    if (!xfb_ok()) return set_err(GL_INVALID_OPERATION);
    gen_names(ctx().xfb_objects, n, ids);
}

void glDeleteTransformFeedbacks(GLsizei n, const GLuint* ids) {
    if (begin_reject()) return;
    GlContext& g = ctx();
    if (n < 0) return set_err(GL_INVALID_VALUE);
    auto known = [&](GLuint id) { return id && id <= g.xfb_objects.count && g.xfb_objects[id - 1u].allocated; };
    for (GLsizei i = 0; ids && i < n; ++i)
        if (known(ids[i]) && (ids[i] == g.xfb.object ? g.xfb.active : g.xfb_objects[ids[i] - 1u].active)) return set_err(GL_INVALID_OPERATION);
    for (GLsizei i = 0; ids && i < n; ++i) {
        if (!known(ids[i])) continue;
        if (ids[i] == g.xfb.object) glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
        object_restart(ids[i]);
        if (g.xfb.appends == ids[i] + 1u) g.xfb.appends = 0u;
        g.xfb_objects[ids[i] - 1u] = {};
        label_drop(GL_TRANSFORM_FEEDBACK, ids[i]);
    }
    sweep_buffers();
}

GLboolean glIsTransformFeedback(GLuint id) {
    if (begin_reject()) return GL_FALSE;
    const GlContext& g = ctx();
    return id && id <= g.xfb_objects.count && g.xfb_objects[id - 1u].created ? GL_TRUE : GL_FALSE;
}

void glBindTransformFeedback(GLenum target, GLuint id) {
    if (gl_compile([=] { glBindTransformFeedback(target, id); })) return;
    GlContext& g = ctx();
    if (target != GL_TRANSFORM_FEEDBACK || !xfb_ok()) return set_err(GL_INVALID_ENUM);
    if (g.xfb.recording() || id > g.xfb_objects.count || (id && !g.xfb_objects[id - 1u].allocated)) return set_err(GL_INVALID_OPERATION);
    if (id) g.xfb_objects[id - 1u].created = true;
    if (id == g.xfb.object) return;
    xfb_count_close();
    auto at = [&](uint32_t o) -> GlXfbObject& { return o ? g.xfb_objects[o - 1u] : g.xfb_default; };
    at(g.xfb.object) = g.xfb;
    static_cast<GlXfbObject&>(g.xfb) = at(id);
    g.xfb.object = id;
    sweep_buffers();
}

void glPauseTransformFeedback() {
    if (gl_compile([] { glPauseTransformFeedback(); })) return;
    GlContext& g = ctx();
    if (!g.xfb.recording()) return set_err(GL_INVALID_OPERATION);
    glsl_imm_flush(), flush_tris();
    g.xfb.paused = true;
}

void glResumeTransformFeedback() {
    if (gl_compile([] { glResumeTransformFeedback(); })) return;
    GlContext& g = ctx();
    GLuint prog[kGlStages];
    glsl_programs_used(prog);
    bool same = g.xfb.active && g.xfb.paused;
    for (uint32_t s = 0; s < kGlStages; ++s) same &= prog[s] == g.xfb.prog[s];
    if (!same) return set_err(GL_INVALID_OPERATION);
    glsl_imm_flush(), flush_tris(); // not recorded
    g.xfb.paused = false;
}

void glDrawTransformFeedback(GLenum mode, GLuint id) { glDrawTransformFeedbackStreamInstanced(mode, id, 0, 1); }

// GL_ARB_transform_feedback3
namespace {
bool stream_ok(GLenum target, GLuint index) {
    const bool per_stream = xfb_ok() && (target == GL_PRIMITIVES_GENERATED || target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
    return index < (per_stream ? vertex_streams() : 1u) || !query_slot(target) || (set_err(GL_INVALID_VALUE), false);
}
} // namespace

void glBeginQueryIndexed(GLenum target, GLuint index, GLuint id) {
    if (gl_compile([=] { glBeginQueryIndexed(target, index, id); })) return;
    if (stream_ok(target, index)) query_start(target, index, id);
}

void glEndQueryIndexed(GLenum target, GLuint index) {
    if (gl_compile([=] { glEndQueryIndexed(target, index); })) return;
    if (stream_ok(target, index)) query_stop(target, index);
}

void glGetQueryIndexediv(GLenum target, GLuint index, GLenum pname, GLint* params) {
    if (!begin_reject() && stream_ok(target, index)) query_info(target, index, pname, params);
}

void glDrawTransformFeedbackStream(GLenum mode, GLuint id, GLuint stream) { glDrawTransformFeedbackStreamInstanced(mode, id, stream, 1); }

void glDrawTransformFeedbackStreamInstanced(GLenum mode, GLuint id, GLuint stream, GLsizei instances) {
    if (gl_compile([=] { glDrawTransformFeedbackStreamInstanced(mode, id, stream, instances); })) return;
    if (stream >= vertex_streams()) return set_err(GL_INVALID_VALUE);
    if (instances < 0 || (id && !glIsTransformFeedback(id))) return set_err(GL_INVALID_VALUE);
    const GlXfbObject* o = xfb_object(id);
    if (!o || !o->ended) return set_err(GL_INVALID_OPERATION);
    glsl_imm_flush(), flush_tris();
    const uint64_t n = xfb_verts(*o, id, stream);
    glDrawArraysInstanced(mode, 0, n < 0x7fffffffu ? static_cast<GLsizei>(n) : 0x7fffffff, instances);
}

// GL_ARB_transform_feedback_instanced
void glDrawTransformFeedbackInstanced(GLenum mode, GLuint id, GLsizei instances) { glDrawTransformFeedbackStreamInstanced(mode, id, 0, instances); }

} // extern "C"
