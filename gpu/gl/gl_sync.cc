// Fence sync objects (GL 3.2 section 5.2, GL_ARB_sync) and draws with a base vertex (GL_ARB_draw_elements_base_vertex)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gl/gl_int.h"

using namespace glint;

namespace {

GlSync* find_sync(GLsync s) {
    GlContext& g = ctx();
    const uintptr_t i = reinterpret_cast<uintptr_t>(s);
    return i && i <= g.syncs.count && g.syncs[i - 1u].allocated ? &g.syncs[i - 1u] : nullptr;
}

uint32_t sync_query(GLsync s) { return kSyncQuery + static_cast<uint32_t>(reinterpret_cast<uintptr_t>(s) - 1u); }

bool poll(GLsync s, GlSync& o) {
    uint64_t v;
    if (!o.signaled) o.signaled = query_poll(sync_query(s), false, v) != QueryPoll::kPending;
    return o.signaled;
}

// Adds v to the indices of the draws in its scope
struct BaseVertex {
    explicit BaseVertex(GLint v) { ctx().base_vertex = v; }
    ~BaseVertex() { ctx().base_vertex = 0; }
    BaseVertex(const BaseVertex&) = delete;
    BaseVertex& operator=(const BaseVertex&) = delete;
};

} // namespace

// Most work ends within a few polls; longer waits sleep between them, so other clients are served
void glint::sync_finish() {
    if (!ctx().glsl) return; // drivers without the pipe run synchronously
    query_cmd(abi::GpuCmdOp::kPipeQueryBegin, kFinishQuery, static_cast<uint32_t>(abi::PipeQueryType::kFence));
    query_cmd(abi::GpuCmdOp::kPipeQueryEnd, kFinishQuery);
    constexpr uint32_t kPolls = 64;
    uint64_t v;
    for (uint32_t i = 0; query_poll(kFinishQuery, false, v) == QueryPoll::kPending; ++i)
        if (i >= kPolls) sleep_ms(1u);
}

// Earlier commands reach the server first but need not have completed
bool glint::gl_timestamp(GLint64& ns) {
    if (!query_timer_bits()) return false;
    uint64_t v = 0;
    query_cmd(abi::GpuCmdOp::kPipeQueryBegin, kNowQuery, kQueryStamp, abi::kPipeQueryNow);
    query_cmd(abi::GpuCmdOp::kPipeQueryEnd, kNowQuery);
    (void)query_poll(kNowQuery, true, v);
    ns = static_cast<GLint64>(v);
    return true;
}

extern "C" {

GLsync glFenceSync(GLenum condition, GLbitfield flags) {
    if (begin_reject()) return nullptr;
    GlContext& g = ctx();
    if (condition != GL_SYNC_GPU_COMMANDS_COMPLETE) return set_err(GL_INVALID_ENUM), nullptr;
    if (flags) return set_err(GL_INVALID_VALUE), nullptr;
    size_t i = 0;
    while (i < g.syncs.count && g.syncs[i].allocated) ++i;
    if (i == g.syncs.count && !g.syncs.resize(i + 1u)) return set_err(GL_OUT_OF_MEMORY), nullptr;
    g.syncs[i] = GlSync{true, g.glsl == nullptr}; // drivers without the pipe run synchronously
    flush_tris();
    const GLsync s = reinterpret_cast<GLsync>(i + 1u);
    if (g.glsl) {
        query_cmd(abi::GpuCmdOp::kPipeQueryBegin, sync_query(s), static_cast<uint32_t>(abi::PipeQueryType::kFence));
        query_cmd(abi::GpuCmdOp::kPipeQueryEnd, sync_query(s));
    }
    return s;
}

GLboolean glIsSync(GLsync sync) {
    if (begin_reject()) return GL_FALSE;
    return find_sync(sync) ? GL_TRUE : GL_FALSE;
}

void glDeleteSync(GLsync sync) {
    if (begin_reject() || !sync) return;
    GlSync* o = find_sync(sync);
    if (!o) return set_err(GL_INVALID_VALUE);
    if (ctx().glsl) query_cmd(abi::GpuCmdOp::kPipeQueryDestroy, sync_query(sync));
    *o = GlSync{};
}

// Polls, so that a long wait does not hold up the server's other clients
GLenum glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    if (begin_reject()) return GL_WAIT_FAILED;
    GlSync* o = find_sync(sync);
    if (!o || (flags & ~static_cast<GLbitfield>(GL_SYNC_FLUSH_COMMANDS_BIT))) return set_err(GL_INVALID_VALUE), GLenum{GL_WAIT_FAILED};
    if (poll(sync, *o)) return GL_ALREADY_SIGNALED;
    constexpr GLuint64 kStep = 1000000u; // one sleep lasts at least 1 ms
    while (timeout) {
        sleep_ms(1u);
        if (poll(sync, *o)) return GL_CONDITION_SATISFIED;
        timeout -= timeout < kStep ? timeout : kStep;
    }
    return GL_TIMEOUT_EXPIRED;
}

// The server executes the commands of a context in order
void glWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    if (begin_reject()) return;
    if (!find_sync(sync) || flags || timeout != GL_TIMEOUT_IGNORED) return set_err(GL_INVALID_VALUE);
}

void glGetSynciv(GLsync sync, GLenum pname, GLsizei size, GLsizei* length, GLint* values) {
    if (begin_reject()) return;
    GlSync* o = find_sync(sync);
    if (!o || size < 0) return set_err(GL_INVALID_VALUE);
    GLint v;
    switch (pname) {
    case GL_OBJECT_TYPE:    v = GL_SYNC_FENCE; break;
    case GL_SYNC_STATUS:    v = poll(sync, *o) ? GL_SIGNALED : GL_UNSIGNALED; break;
    case GL_SYNC_CONDITION: v = GL_SYNC_GPU_COMMANDS_COMPLETE; break;
    case GL_SYNC_FLAGS:     v = 0; break;
    default:                return set_err(GL_INVALID_ENUM);
    }
    const GLsizei n = size > 0 && values ? 1 : 0;
    if (n) *values = v;
    if (length) *length = n;
}

void glGetInteger64v(GLenum pname, GLint64* params) {
    if (begin_reject() || !params) return;
    if (pname == GL_TIMESTAMP && gl_timestamp(*params)) return;
    if (pname == GL_MAX_SERVER_WAIT_TIMEOUT) return (void)(*params = 0x7fffffffffffffffll);
    GLint v[16] = {};
    const ErrScope err;
    glGetIntegerv(pname, v);
    if (!err.ok()) return;
    for (int i = 0, n = state_count(pname); i < n && i < 16; ++i) params[i] = v[i];
}

void glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const GLvoid* indices, GLint base) {
    const BaseVertex scope(base);
    glDrawElements(mode, count, type, indices);
}
void glDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid* indices, GLint base) {
    const BaseVertex scope(base);
    glDrawRangeElements(mode, start, end, count, type, indices);
}
void glDrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const GLvoid* indices, GLsizei instances, GLint base) {
    const BaseVertex scope(base);
    glDrawElementsInstanced(mode, count, type, indices, instances);
}
void glMultiDrawElementsBaseVertex(GLenum mode, const GLsizei* count, GLenum type, const GLvoid* const* indices, GLsizei draws, const GLint* base) {
    if (mode > last_draw_mode()) return set_err(GL_INVALID_ENUM);
    if (draws < 0) return set_err(GL_INVALID_VALUE);
    if (!count || !indices || !base) return;
    for (GLsizei i = 0; i < draws; ++i)
        if (count[i] < 0) return set_err(GL_INVALID_VALUE);
    for (GLsizei i = 0; i < draws; ++i)
        if (count[i]) glDrawElementsBaseVertex(mode, count[i], type, indices[i], base[i]);
}

} // extern "C"
