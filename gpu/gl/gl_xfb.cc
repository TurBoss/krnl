// Transform feedback (GL 3.0 section 2.15, GL_EXT_transform_feedback): buffer bindings and primitive queries
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gl/gl_int.h"

namespace glint {

bool xfb_ok() { return ctx().glsl && (ctx().pipe_caps.features & abi::kPipeFeatStreamOut); }

uint32_t* query_slot(GLenum target) {
    GlContext& g = ctx();
    const uint32_t t = query_target(target);
    if (t != kNoQueryTarget) return &g.active_query[t];
    if (!xfb_ok()) return nullptr;
    return target == GL_PRIMITIVES_GENERATED ? &g.xfb.query[0]
         : target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN ? &g.xfb.query[1] : nullptr;
}

uint64_t xfb_count(GLenum target) {
    glsl_imm_flush(); // counted when drawn
    const GlXfb& x = ctx().xfb;
    return target == GL_PRIMITIVES_GENERATED ? x.generated : x.written;
}

// Primitive modes allowed while transform feedback records (GL 3.0 table 2.14); its buffers must not be mapped
bool xfb_mode_ok(GLenum mode) {
    GlContext& g = ctx();
    const GlXfb& x = g.xfb;
    if (!x.active && !gs_active()) return true;
    const GLenum out = glsl_draw_class(mode);
    bool ok = out != kNoDrawClass && (!x.active || x.mode == out);
    const uint32_t used = x.active ? glsl_capture_buffers() : 0u;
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
    constexpr abi::PipeQueryType kTypes[2] = {abi::PipeQueryType::kPrimsGenerated, abi::PipeQueryType::kPrimsWritten};
    for (uint32_t i = 0; i < 2; ++i) {
        GlQuery* q = find_query(g, g.xfb.query[i]);
        if (!q) continue;
        if (on) query_cmd(abi::GpuCmdOp::kPipeQueryBegin, g.xfb.query[i], static_cast<uint32_t>(kTypes[i]), q->gpu_part ? abi::kPipeQueryResume : 0u);
        else query_cmd(abi::GpuCmdOp::kPipeQueryEnd, g.xfb.query[i]);
        q->on_server = q->gpu_part = true;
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
    if (g.xfb.active) return set_err(GL_INVALID_OPERATION), nullptr;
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
    if (target == GL_UNIFORM_BUFFER && ubo_ok() && !begin_reject()) return ubo_bind(index, buffer, 0, 0);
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
    if (target == GL_UNIFORM_BUFFER && ubo_ok() && !begin_reject()) {
        if (buffer && (offset < 0 || size <= 0 || offset % static_cast<GLintptr>(kUboAlign))) return set_err(GL_INVALID_VALUE);
        return ubo_bind(index, buffer, offset, size);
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
    g.xfb.active = true, g.xfb.mode = mode, g.xfb.verts = 0u;
}

void glEndTransformFeedback() {
    if (gl_compile([] { glEndTransformFeedback(); })) return;
    GlContext& g = ctx();
    if (!g.xfb.active) return set_err(GL_INVALID_OPERATION);
    glsl_imm_flush(), flush_tris();
    g.xfb.active = false;
}

} // extern "C"
