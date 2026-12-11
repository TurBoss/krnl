#include "gl/gl.h"
#include "abi/drm.h"
#include "abi/endian.h"
#include "common/math.h"
#include "common/ring_client.h"
#include "core/ir/ir.h"
#include "core/state.h"
#include "core/util/sw_tnl.h"

namespace {

using gpu::core::CullMode;
using gpu::core::ViewportState;
using gpu::core::util::ClipVertex;
using gpu::core::util::Mat4;
using gpu::core::util::ScreenTri;

uintptr_t gl_shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000240000ULL;
#else
    return 0x10240000U;
#endif
}

constexpr size_t kMatrixStackDepth = 8;
constexpr size_t kMaxGlTextures    = 8;
constexpr size_t kMaxGlBuffers     = 8;
constexpr size_t kMaxGlShaders     = 8;
constexpr size_t kMaxGlPrograms    = 4;
constexpr size_t kMaxBatchTris     = 42; // 42 * 84 B = 3528 B (< 4032 B SHM limit)
constexpr size_t kVboArenaBytes    = 32u * 1024u;

uint8_t g_vbo_arena[kVboArenaBytes];
size_t  g_vbo_arena_used = 0u;

struct GlBuffer {
    bool     allocated = false;
    uint8_t* ptr = nullptr;
    size_t   size = 0u;
};

struct GlShader {
    bool   allocated = false, compiled = false;
    GLenum type = 0u;
    bool   uses_tex = false, invert_rgb = false;
    char   tgsi[512]{};
    size_t tgsi_len = 0u;
};

struct GlProgram {
    bool     allocated = false, linked = false;
    uint32_t vs_id = 0u, fs_id = 0u, gpu_fs_id = 0u;
};

struct GlTexture {
    bool     allocated = false;
    uint32_t gem_handle = 0u, width = 0u, height = 0u;
};

struct GlImmVert {
    float x, y, z, r, g, b, a, u, v;
};

struct GlContext {
    bool      ready = false;
    abi::IoRing ring{};
    int32_t   drm_fd = -1, shm_id = -1;
    char*     shm_buf = nullptr;
    char      driver[16]{};
    uint32_t  width = 0u, height = 0u, caps = 0u;
    uint32_t  bo[2] = {abi::kDrmHandleScanout, abi::kDrmHandleScanout};
    uint32_t  z_bo = 0u, cur_buf = 0u;
    bool      double_buf = false;

    // Pipeline state
    ViewportState vp{};
    uint32_t  clear_rgb = 0u;
    uint16_t  clear_z16 = 0xFFFFu;
    bool      depth_test = false, depth_write = true, tex_2d = false, cull_en = false;
    bool      blend_en = false, blend_add = false, scissor_en = false;
    bool      lighting_en = false, light0_en = false;
    uint32_t  sc_x = 0u, sc_y = 0u, sc_w = 0u, sc_h = 0u;
    bool      scissor_dirty = false;
    CullMode  cull_mode = CullMode::kBack;
    uint32_t  bound_tex = 0u, bound_vbo = 0u, bound_ibo = 0u, active_prog = 0u;
    bool      state_dirty = true;
    float     cur_nx = 0.0f, cur_ny = 0.0f, cur_nz = 1.0f;
    float     light_pos[4]  = {0.5f, 0.7f, 0.8f, 0.0f};
    float     light_amb[3]  = {0.22f, 0.22f, 0.25f};
    float     light_diff[3] = {0.85f, 0.85f, 0.85f};

    // Matrix stacks
    GLenum    mat_mode = GL_MODELVIEW;
    Mat4      mv_stack[kMatrixStackDepth]{};
    Mat4      proj_stack[kMatrixStackDepth]{};
    size_t    mv_top = 0u, proj_top = 0u;
    Mat4      mvp_cached{};
    bool      mvp_dirty = true;

    // Textures
    GlTexture textures[kMaxGlTextures]{};

    // Command stream builder (auto-flushes before exceeding 4032 B SHM limit)
    uint8_t   cs[3968]{};
    size_t    cs_pos = 0u;

    // Batched screen-space triangles
    ScreenTri tri_batch[kMaxBatchTris]{};
    size_t    tri_count = 0u;
    bool      batch_tex = false;
    uint32_t  batch_tex_gem = 0u;

    // Immediate-mode state
    bool      in_begin = false;
    GLenum    begin_mode = GL_TRIANGLES;
    float     cur_r = 1.0f, cur_g = 1.0f, cur_b = 1.0f, cur_a = 1.0f, cur_u = 0.0f, cur_v = 0.0f;
    GlImmVert imm_verts[4]{};
    size_t    imm_cnt = 0u;

    // VBOs & GLSL objects
    GlBuffer  buffers[kMaxGlBuffers]{};
    GlShader  shaders[kMaxGlShaders]{};
    GlProgram programs[kMaxGlPrograms]{};
    uint32_t  next_gpu_shader_id = 1u;

    // Vertex array pointers
    bool        va_pos_en = false, va_col_en = false, va_uv_en = false;
    const void* va_pos_ptr = nullptr;
    const void* va_col_ptr = nullptr;
    const void* va_uv_ptr  = nullptr;
    GLint       va_pos_sz = 3, va_col_sz = 3, va_uv_sz = 2;
    GLsizei     va_pos_stride = 0, va_col_stride = 0, va_uv_stride = 0;
};

GlContext g_gl{};

bool drm_call(const abi::DrmReq& req, abi::DrmResp* resp_out) {
    const auto* rb = reinterpret_cast<const uint8_t*>(&req);
    for (size_t i = 0; i < sizeof(req); ++i) g_gl.shm_buf[i] = static_cast<char>(rb[i]);
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(g_gl.drm_fd), 0, sizeof(req), 0, 10);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = static_cast<uint32_t>(g_gl.shm_id);
    int32_t wres = abi::kErrAgain;
    while (wres == abi::kErrAgain) wres = usr::ring_call(g_gl.ring, wr);
    if (wres < 0) return false;
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(g_gl.drm_fd), 0, sizeof(abi::DrmResp), 0, 11);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = static_cast<uint32_t>(g_gl.shm_id);
    int32_t rres = abi::kErrAgain;
    while (rres == abi::kErrAgain) rres = usr::ring_call(g_gl.ring, rd);
    if (rres < static_cast<int32_t>(sizeof(abi::DrmResp))) return false;
    if (resp_out) {
        auto* db = reinterpret_cast<uint8_t*>(resp_out);
        for (size_t i = 0; i < sizeof(abi::DrmResp); ++i) db[i] = static_cast<uint8_t>(g_gl.shm_buf[i]);
        return resp_out->status == 0;
    }
    return true;
}

bool drm_submit_cs(const uint8_t* cs, size_t cs_bytes) {
    if (cs_bytes == 0u || sizeof(abi::DrmReq) + cs_bytes > 4096u) return false;
    abi::DrmReq req{};
    req.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit);
    req.cs_bytes = static_cast<uint32_t>(cs_bytes);
    const auto* rb = reinterpret_cast<const uint8_t*>(&req);
    for (size_t i = 0; i < sizeof(req); ++i) g_gl.shm_buf[i] = static_cast<char>(rb[i]);
    for (size_t i = 0; i < cs_bytes; ++i) g_gl.shm_buf[sizeof(req) + i] = static_cast<char>(cs[i]);
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(g_gl.drm_fd),
                                0, static_cast<uint32_t>(sizeof(req) + cs_bytes), 0, 12);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = static_cast<uint32_t>(g_gl.shm_id);
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(g_gl.ring, wr);
    if (r < 0) return false;
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(g_gl.drm_fd),
                                0, sizeof(abi::DrmResp), 0, 13);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = static_cast<uint32_t>(g_gl.shm_id);
    int32_t rr = abi::kErrAgain;
    while (rr == abi::kErrAgain) rr = usr::ring_call(g_gl.ring, rd);
    return rr >= static_cast<int32_t>(sizeof(abi::DrmResp));
}

void flush_cs() {
    if (g_gl.cs_pos == 0u) return;
    drm_submit_cs(g_gl.cs, g_gl.cs_pos);
    g_gl.cs_pos = 0u;
}

void cs_reserve(size_t bytes) {
    if (g_gl.cs_pos + bytes > sizeof(g_gl.cs)) flush_cs();
}

void cs_push(uint32_t v) {
    abi::wr_le32(g_gl.cs + g_gl.cs_pos, v);
    g_gl.cs_pos += 4u;
}

void emit_state_if_dirty() {
    if (g_gl.scissor_dirty) {
        cs_reserve(20u);
        cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dSetScissor, 5u));
        cs_push(g_gl.sc_x);
        cs_push(g_gl.sc_y);
        cs_push(g_gl.sc_w);
        cs_push(g_gl.sc_h);
        g_gl.scissor_dirty = false;
    }
    if (!g_gl.state_dirty) return;
    cs_reserve(12u);
    uint32_t fl = 0u;
    if (g_gl.depth_test && g_gl.z_bo != 0u) fl |= abi::k3dStateDepthTest;
    if (g_gl.depth_write && g_gl.z_bo != 0u) fl |= abi::k3dStateDepthWrite;
    if (g_gl.blend_en) fl |= abi::k3dStateBlend;
    if (g_gl.blend_en && g_gl.blend_add) fl |= abi::k3dStateBlendAdd;
    if (g_gl.scissor_en) fl |= abi::k3dStateScissor;
    cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dSetState, 3u));
    cs_push(g_gl.z_bo);
    cs_push(fl);
    g_gl.state_dirty = false;
}

void flush_tris() {
    if (g_gl.tri_count == 0u) return;
    emit_state_if_dirty();
    const uint32_t target = g_gl.bo[g_gl.cur_buf];
    if (g_gl.batch_tex && g_gl.batch_tex_gem != 0u) {
        const size_t words = 4u + g_gl.tri_count * 21u;
        cs_reserve(words * 4u);
        cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dDrawTexTrisZ, static_cast<uint16_t>(words)));
        cs_push(target);
        cs_push(g_gl.batch_tex_gem);
        cs_push(static_cast<uint32_t>(g_gl.tri_count));
        for (size_t i = 0; i < g_gl.tri_count; ++i) {
            for (int k = 0; k < 3; ++k) {
                const auto& v = g_gl.tri_batch[i].v[k];
                cs_push(static_cast<uint32_t>(v.x));
                cs_push(static_cast<uint32_t>(v.y));
                cs_push(static_cast<uint32_t>(v.z16));
                cs_push(v.rgb);
                cs_push(static_cast<uint32_t>(v.u16));
                cs_push(static_cast<uint32_t>(v.v16));
                cs_push(static_cast<uint32_t>(v.q16));
            }
        }
    } else {
        const size_t words = 3u + g_gl.tri_count * 12u;
        cs_reserve(words * 4u);
        cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dDrawTrisZ, static_cast<uint16_t>(words)));
        cs_push(target);
        cs_push(static_cast<uint32_t>(g_gl.tri_count));
        for (size_t i = 0; i < g_gl.tri_count; ++i) {
            for (int k = 0; k < 3; ++k) {
                const auto& v = g_gl.tri_batch[i].v[k];
                cs_push(static_cast<uint32_t>(v.x));
                cs_push(static_cast<uint32_t>(v.y));
                cs_push(static_cast<uint32_t>(v.z16));
                cs_push(v.rgb);
            }
        }
    }
    g_gl.tri_count = 0u;
}

Mat4& cur_matrix() {
    return (g_gl.mat_mode == GL_PROJECTION)
        ? g_gl.proj_stack[g_gl.proj_top]
        : g_gl.mv_stack[g_gl.mv_top];
}

const Mat4& get_mvp() {
    if (g_gl.mvp_dirty) {
        g_gl.mvp_cached = gpu::core::util::mat4_mul(
            g_gl.proj_stack[g_gl.proj_top], g_gl.mv_stack[g_gl.mv_top]);
        g_gl.mvp_dirty = false;
    }
    return g_gl.mvp_cached;
}

uint32_t active_tex_gem() {
    if (!g_gl.tex_2d || g_gl.bound_tex == 0u || g_gl.bound_tex > kMaxGlTextures) return 0u;
    return g_gl.textures[g_gl.bound_tex - 1u].gem_handle;
}

void submit_model_tri(const GlImmVert& a, const GlImmVert& b, const GlImmVert& c) {
    const uint32_t tgem = active_tex_gem();
    const bool use_tex = (tgem != 0u);
    if (g_gl.tri_count > 0u && (g_gl.batch_tex != use_tex || g_gl.batch_tex_gem != tgem)) {
        flush_tris();
    }
    g_gl.batch_tex = use_tex;
    g_gl.batch_tex_gem = tgem;

    const Mat4& mvp = get_mvp();
    const ClipVertex c0 = gpu::core::util::transform_vertex(mvp, a.x, a.y, a.z, a.r, a.g, a.b, a.u, a.v, a.a);
    const ClipVertex c1 = gpu::core::util::transform_vertex(mvp, b.x, b.y, b.z, b.r, b.g, b.b, b.u, b.v, b.a);
    const ClipVertex c2 = gpu::core::util::transform_vertex(mvp, c.x, c.y, c.z, c.r, c.g, c.b, c.u, c.v, c.a);

    ScreenTri out_tris[2]{};
    const CullMode cm = g_gl.cull_en ? g_gl.cull_mode : CullMode::kNone;
    const size_t n = gpu::core::util::clip_and_project_tri(c0, c1, c2, g_gl.vp, cm, out_tris);
    for (size_t i = 0; i < n; ++i) {
        if (g_gl.tri_count >= kMaxBatchTris) flush_tris();
        g_gl.tri_batch[g_gl.tri_count++] = out_tris[i];
    }
}

uint8_t clamp_u8(float f) {
    if (f <= 0.0f) return 0u;
    if (f >= 1.0f) return 255u;
    return static_cast<uint8_t>(f * 255.0f);
}

} // namespace

bool glCreateContext() {
    g_gl = GlContext{};
    usr::ring_init(g_gl.ring);

    g_gl.shm_id = usr::ring_call(g_gl.ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 4096, 0, 1));
    g_gl.shm_buf = reinterpret_cast<char*>(gl_shm_va());
    if (g_gl.shm_id <= 0 ||
        usr::ring_call(g_gl.ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(g_gl.shm_id),
                                                gl_shm_va(), 4096, 0, 2)) != 0) {
        return false;
    }

    g_gl.drm_fd = usr::p9_open(g_gl.ring, "/dev/dri/card0", abi::kOpenRead | abi::kOpenWrite);
    for (int tries = 0; g_gl.drm_fd < 0 && tries < 60; ++tries) {
        usr::ring_call(g_gl.ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 3));
        g_gl.drm_fd = usr::p9_open(g_gl.ring, "/dev/dri/card0", abi::kOpenRead | abi::kOpenWrite);
    }
    if (g_gl.drm_fd < 0) return false;

    abi::DrmReq rq{};
    rq.op = static_cast<uint32_t>(abi::DrmOp::kGetResources);
    abi::DrmResp res{};
    if (!drm_call(rq, &res) || res.width == 0u || res.height == 0u) return false;

    g_gl.width  = res.width;
    g_gl.height = res.height;
    g_gl.caps   = res.caps;
    for (size_t i = 0; i < sizeof(g_gl.driver); ++i) g_gl.driver[i] = res.driver[i];
    g_gl.vp = ViewportState{0.0f, 0.0f, static_cast<float>(res.width), static_cast<float>(res.height), 0.0f, 1.0f};
    g_gl.mv_stack[0]   = Mat4::identity();
    g_gl.proj_stack[0] = Mat4::identity();

    // Allocate double-buffered color BOs + 16-bit depth BO.
    abi::DrmReq gc{};
    gc.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
    gc.flags = abi::kGemFlagScanout | abi::kGemFlagVram;
    gc.width = res.width;
    gc.height = res.height;
    gc.bpp = 32u;
    abi::DrmResp r0{};
    if (drm_call(gc, &r0) && r0.handle != 0u) {
        g_gl.bo[0] = r0.handle;
        g_gl.bo[1] = r0.handle;
        gc.flags = abi::kGemFlagVram;
        abi::DrmResp r1{};
        if (drm_call(gc, &r1) && r1.handle != 0u) {
            g_gl.bo[1] = r1.handle;
            g_gl.double_buf = true;
        }
    }
    abi::DrmReq zgc{};
    zgc.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
    zgc.flags = abi::kGemFlagVram | abi::kGemFlagDepth;
    zgc.width = res.width;
    zgc.height = res.height;
    zgc.bpp = 16u;
    abi::DrmResp zr{};
    if (drm_call(zgc, &zr) && zr.handle != 0u) g_gl.z_bo = zr.handle;

    g_gl.cur_buf = g_gl.double_buf ? 1u : 0u;
    g_gl.ready = true;
    return true;
}

void glDestroyContext() {
    if (!g_gl.ready) return;
    flush_tris();
    flush_cs();

    abi::DrmReq pf{};
    pf.op = static_cast<uint32_t>(abi::DrmOp::kPageFlip);
    pf.handle = abi::kDrmHandleScanout;
    abi::DrmResp pfr{};
    drm_call(pf, &pfr);

    auto close_bo = [](uint32_t h) {
        if (h == 0u || h == abi::kDrmHandleScanout) return;
        abi::DrmReq cl{};
        cl.op = static_cast<uint32_t>(abi::DrmOp::kGemClose);
        cl.handle = h;
        abi::DrmResp clr{};
        drm_call(cl, &clr);
    };
    for (size_t i = 0; i < kMaxGlTextures; ++i) close_bo(g_gl.textures[i].gem_handle);
    close_bo(g_gl.z_bo);
    if (g_gl.double_buf) close_bo(g_gl.bo[1]);
    close_bo(g_gl.bo[0]);

    usr::ring_call(g_gl.ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(g_gl.drm_fd), 0, 0, 0, 20));
    g_gl.ready = false;
}

void glSwapBuffers(bool vsync) {
    if (!g_gl.ready) return;
    flush_tris();
    cs_reserve(28u);
    cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::kPresent, 7u));
    cs_push(g_gl.bo[g_gl.cur_buf]);
    cs_push(0u);
    cs_push(0u);
    cs_push(0u);
    cs_push(0u);
    cs_push(vsync ? abi::kPageFlipFlagVsync : 0u);
    flush_cs();
    if (g_gl.double_buf) g_gl.cur_buf ^= 1u;
}

const char* glGetDriverName()  { return g_gl.driver; }
uint32_t    glGetWidth()       { return g_gl.width; }
uint32_t    glGetHeight()      { return g_gl.height; }
bool        glHasHw3d()        { return (g_gl.caps & abi::kDrmCap3dAccel) != 0u; }
bool        glHasDoubleBuffer(){ return g_gl.double_buf; }
bool        glHasDepthBuffer() { return g_gl.z_bo != 0u; }

void glViewport(GLint x, GLint y, GLsizei width, GLsizei height) {
    flush_tris();
    g_gl.vp.x = static_cast<float>(x);
    g_gl.vp.y = static_cast<float>(y);
    g_gl.vp.width = static_cast<float>(width);
    g_gl.vp.height = static_cast<float>(height);
}

void glScissor(GLint x, GLint y, GLsizei width, GLsizei height) {
    flush_tris();
    g_gl.sc_x = x > 0 ? static_cast<uint32_t>(x) : 0u;
    g_gl.sc_y = y > 0 ? static_cast<uint32_t>(y) : 0u;
    g_gl.sc_w = width > 0 ? static_cast<uint32_t>(width) : 0u;
    g_gl.sc_h = height > 0 ? static_cast<uint32_t>(height) : 0u;
    g_gl.scissor_dirty = true;
}

void glBlendFunc(GLenum sfactor, GLenum dfactor) {
    flush_tris();
    g_gl.blend_add = (sfactor == GL_ONE && dfactor == GL_ONE);
    g_gl.state_dirty = true;
}

void glNormal3f(GLfloat nx, GLfloat ny, GLfloat nz) {
    g_gl.cur_nx = nx; g_gl.cur_ny = ny; g_gl.cur_nz = nz;
}

void glLightfv(GLenum light, GLenum pname, const GLfloat* params) {
    if (light != GL_LIGHT0 || !params) return;
    if (pname == GL_POSITION) {
        for (int i = 0; i < 4; ++i) g_gl.light_pos[i] = params[i];
    } else if (pname == GL_AMBIENT) {
        for (int i = 0; i < 3; ++i) g_gl.light_amb[i] = params[i];
    } else if (pname == GL_DIFFUSE) {
        for (int i = 0; i < 3; ++i) g_gl.light_diff[i] = params[i];
    }
}

void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat /*a*/) {
    g_gl.clear_rgb = (static_cast<uint32_t>(clamp_u8(r)) << 16) |
                     (static_cast<uint32_t>(clamp_u8(g)) << 8)  |
                     static_cast<uint32_t>(clamp_u8(b));
}

void glClearDepth(GLdouble depth) {
    float d = static_cast<float>(depth);
    if (d < 0.0f) d = 0.0f;
    if (d > 1.0f) d = 1.0f;
    g_gl.clear_z16 = static_cast<uint16_t>(d * 65535.0f);
}

void glClear(GLbitfield mask) {
    if (!g_gl.ready) return;
    flush_tris();
    if ((mask & GL_COLOR_BUFFER_BIT) != 0u) {
        cs_reserve(12u);
        cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dClear, 3u));
        cs_push(g_gl.bo[g_gl.cur_buf]);
        cs_push(g_gl.clear_rgb);
    }
    if ((mask & GL_DEPTH_BUFFER_BIT) != 0u && g_gl.z_bo != 0u) {
        cs_reserve(12u);
        cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dClearDepth, 3u));
        cs_push(g_gl.z_bo);
        cs_push(static_cast<uint32_t>(g_gl.clear_z16));
    }
}

void glEnable(GLenum cap) {
    flush_tris();
    if (cap == GL_DEPTH_TEST)        { g_gl.depth_test = true; g_gl.state_dirty = true; }
    else if (cap == GL_TEXTURE_2D)   { g_gl.tex_2d = true; }
    else if (cap == GL_CULL_FACE)    { g_gl.cull_en = true; }
    else if (cap == GL_BLEND)        { g_gl.blend_en = true; g_gl.state_dirty = true; }
    else if (cap == GL_SCISSOR_TEST) { g_gl.scissor_en = true; g_gl.state_dirty = true; }
    else if (cap == GL_LIGHTING)     { g_gl.lighting_en = true; }
    else if (cap == GL_LIGHT0)       { g_gl.light0_en = true; }
}

void glDisable(GLenum cap) {
    flush_tris();
    if (cap == GL_DEPTH_TEST)        { g_gl.depth_test = false; g_gl.state_dirty = true; }
    else if (cap == GL_TEXTURE_2D)   { g_gl.tex_2d = false; }
    else if (cap == GL_CULL_FACE)    { g_gl.cull_en = false; }
    else if (cap == GL_BLEND)        { g_gl.blend_en = false; g_gl.state_dirty = true; }
    else if (cap == GL_SCISSOR_TEST) { g_gl.scissor_en = false; g_gl.state_dirty = true; }
    else if (cap == GL_LIGHTING)     { g_gl.lighting_en = false; }
    else if (cap == GL_LIGHT0)       { g_gl.light0_en = false; }
}

void glCullFace(GLenum mode) {
    g_gl.cull_mode = (mode == GL_FRONT) ? CullMode::kFront : CullMode::kBack;
}

void glDepthMask(GLboolean flag) {
    flush_tris();
    g_gl.depth_write = (flag != GL_FALSE);
    g_gl.state_dirty = true;
}

void glMatrixMode(GLenum mode) { g_gl.mat_mode = mode; }

void glLoadIdentity() {
    cur_matrix() = Mat4::identity();
    g_gl.mvp_dirty = true;
}

void glPushMatrix() {
    if (g_gl.mat_mode == GL_PROJECTION) {
        if (g_gl.proj_top + 1u < kMatrixStackDepth) {
            g_gl.proj_stack[g_gl.proj_top + 1u] = g_gl.proj_stack[g_gl.proj_top];
            ++g_gl.proj_top;
        }
    } else if (g_gl.mv_top + 1u < kMatrixStackDepth) {
        g_gl.mv_stack[g_gl.mv_top + 1u] = g_gl.mv_stack[g_gl.mv_top];
        ++g_gl.mv_top;
    }
}

void glPopMatrix() {
    if (g_gl.mat_mode == GL_PROJECTION) {
        if (g_gl.proj_top > 0u) --g_gl.proj_top;
    } else if (g_gl.mv_top > 0u) {
        --g_gl.mv_top;
    }
    g_gl.mvp_dirty = true;
}

void glMultMatrixf(const GLfloat* m16) {
    Mat4 rhs{};
    for (int i = 0; i < 16; ++i) rhs.m[i] = m16[i];
    cur_matrix() = gpu::core::util::mat4_mul(cur_matrix(), rhs);
    g_gl.mvp_dirty = true;
}

void glTranslatef(GLfloat x, GLfloat y, GLfloat z) {
    Mat4 t = Mat4::identity();
    t.m[12] = x; t.m[13] = y; t.m[14] = z;
    cur_matrix() = gpu::core::util::mat4_mul(cur_matrix(), t);
    g_gl.mvp_dirty = true;
}

void glScalef(GLfloat x, GLfloat y, GLfloat z) {
    Mat4 s = Mat4::identity();
    s.m[0] = x; s.m[5] = y; s.m[10] = z;
    cur_matrix() = gpu::core::util::mat4_mul(cur_matrix(), s);
    g_gl.mvp_dirty = true;
}

void glRotatef(GLfloat angle_deg, GLfloat x, GLfloat y, GLfloat z) {
    const float len2 = x * x + y * y + z * z;
    if (len2 < 1e-12f) return;
    const float inv_l = 1.0f / usr::sqrtf(len2);
    x *= inv_l; y *= inv_l; z *= inv_l;
    const float rad = angle_deg * (usr::kPi / 180.0f);
    const float c = usr::cosf(rad), s = usr::sinf(rad), omc = 1.0f - c;
    Mat4 r = Mat4::identity();
    r.m[0] = x * x * omc + c;     r.m[4] = x * y * omc - z * s; r.m[8]  = x * z * omc + y * s;
    r.m[1] = y * x * omc + z * s; r.m[5] = y * y * omc + c;     r.m[9]  = y * z * omc - x * s;
    r.m[2] = z * x * omc - y * s; r.m[6] = z * y * omc + x * s; r.m[10] = z * z * omc + c;
    cur_matrix() = gpu::core::util::mat4_mul(cur_matrix(), r);
    g_gl.mvp_dirty = true;
}

void glFrustum(GLfloat left, GLfloat right, GLfloat bottom, GLfloat top, GLfloat znear, GLfloat zfar) {
    // [0, 1] depth clip_half_z projection (Y-down screen space matches VirGL/Matrox/SW).
    Mat4 p{};
    p.m[0]  = (2.0f * znear) / (right - left);
    p.m[5]  = -(2.0f * znear) / (top - bottom);
    p.m[8]  = (right + left) / (right - left);
    p.m[9]  = (top + bottom) / (top - bottom);
    p.m[10] = -zfar / (zfar - znear);
    p.m[11] = -1.0f;
    p.m[14] = -(zfar * znear) / (zfar - znear);
    cur_matrix() = gpu::core::util::mat4_mul(cur_matrix(), p);
    g_gl.mvp_dirty = true;
}

void glPerspective(GLfloat fovy_deg, GLfloat aspect, GLfloat znear, GLfloat zfar) {
    const float half_rad = (fovy_deg * 0.5f) * (usr::kPi / 180.0f);
    const float top = znear * (usr::sinf(half_rad) / usr::cosf(half_rad));
    const float right = top * aspect;
    glFrustum(-right, right, -top, top, znear, zfar);
}

void glGenTextures(GLsizei n, GLuint* textures) {
    if (!textures || n <= 0) return;
    GLsizei out = 0;
    for (size_t i = 0; i < kMaxGlTextures && out < n; ++i) {
        if (!g_gl.textures[i].allocated) {
            g_gl.textures[i] = GlTexture{};
            g_gl.textures[i].allocated = true;
            textures[out++] = static_cast<GLuint>(i + 1u);
        }
    }
}

void glBindTexture(GLenum target, GLuint texture) {
    if (target != GL_TEXTURE_2D) return;
    flush_tris();
    g_gl.bound_tex = texture;
}

void glTexImage2D(GLenum target, GLint /*level*/, GLint /*internalformat*/,
                  GLsizei width, GLsizei height, GLint /*border*/,
                  GLenum format, GLenum /*type*/, const void* pixels) {
    if (!g_gl.ready || target != GL_TEXTURE_2D || !pixels || width <= 0 || height <= 0) return;
    if (g_gl.bound_tex == 0u || g_gl.bound_tex > kMaxGlTextures) return;
    flush_tris();
    flush_cs();

    GlTexture& tex = g_gl.textures[g_gl.bound_tex - 1u];
    const uint32_t w = static_cast<uint32_t>(width), h = static_cast<uint32_t>(height);
    if (tex.gem_handle == 0u || tex.width != w || tex.height != h) {
        abi::DrmReq tgc{};
        tgc.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
        tgc.flags = abi::kGemFlagVram;
        tgc.width = w;
        tgc.height = h;
        tgc.bpp = 32u;
        abi::DrmResp tr{};
        if (!drm_call(tgc, &tr) || tr.handle == 0u) return;
        tex.gem_handle = tr.handle;
        tex.width = w;
        tex.height = h;
    }

    // Upload in strips fitting within 4 KiB SHM command buffer (<= 256 pixels/strip).
    const auto* src = reinterpret_cast<const uint32_t*>(pixels);
    const uint32_t max_rows = (w <= 256u) ? (256u / w) : 1u;
    const uint32_t strip_rows = (max_rows > 0u) ? max_rows : 1u;
    for (uint32_t y = 0; y < h; y += strip_rows) {
        const uint32_t rh = (y + strip_rows <= h) ? strip_rows : (h - y);
        const uint32_t count = w * rh;
        if (count > 256u) continue;
        uint8_t tcs[(6u + 256u) * 4u];
        abi::wr_le32(tcs + 0u,  abi::gpu_cmd_hdr(abi::GpuCmdOp::kTexUpload, static_cast<uint16_t>(6u + count)));
        abi::wr_le32(tcs + 4u,  tex.gem_handle);
        abi::wr_le32(tcs + 8u,  0u);
        abi::wr_le32(tcs + 12u, y);
        abi::wr_le32(tcs + 16u, w);
        abi::wr_le32(tcs + 20u, rh);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t px = src[y * w + i];
            if (format == GL_RGBA) {
                // Convert RGBA (R in low byte) -> internal ARGB/BGRA (B in low byte, R in byte 2).
                const uint32_t r = px & 0xFFu, g = (px >> 8) & 0xFFu,
                               b = (px >> 16) & 0xFFu, a = (px >> 24) & 0xFFu;
                px = (a << 24) | (r << 16) | (g << 8) | b;
            }
            abi::wr_le32(tcs + 24u + i * 4u, px);
        }
        drm_submit_cs(tcs, (6u + count) * 4u);
    }
}

void glBegin(GLenum mode) {
    g_gl.in_begin = true;
    g_gl.begin_mode = mode;
    g_gl.imm_cnt = 0u;
}

void glEnd() {
    g_gl.in_begin = false;
    g_gl.imm_cnt = 0u;
}

void glColor3f(GLfloat r, GLfloat g, GLfloat b) {
    g_gl.cur_r = r; g_gl.cur_g = g; g_gl.cur_b = b; g_gl.cur_a = 1.0f;
}

void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    g_gl.cur_r = r; g_gl.cur_g = g; g_gl.cur_b = b; g_gl.cur_a = a;
}

void glTexCoord2f(GLfloat u, GLfloat v) {
    g_gl.cur_u = u; g_gl.cur_v = v;
}

void glVertex3f(GLfloat x, GLfloat y, GLfloat z) {
    if (!g_gl.in_begin) return;
    float r = g_gl.cur_r, g = g_gl.cur_g, b = g_gl.cur_b;
    if (g_gl.lighting_en && g_gl.light0_en) {
        const Mat4& mv = g_gl.mv_stack[g_gl.mv_top];
        const float nx = mv.m[0] * g_gl.cur_nx + mv.m[4] * g_gl.cur_ny + mv.m[8]  * g_gl.cur_nz;
        const float ny = mv.m[1] * g_gl.cur_nx + mv.m[5] * g_gl.cur_ny + mv.m[9]  * g_gl.cur_nz;
        const float nz = mv.m[2] * g_gl.cur_nx + mv.m[6] * g_gl.cur_ny + mv.m[10] * g_gl.cur_nz;
        const float nlen = usr::sqrtf(nx * nx + ny * ny + nz * nz);
        const float lx = g_gl.light_pos[0], ly = g_gl.light_pos[1], lz = g_gl.light_pos[2];
        const float llen = usr::sqrtf(lx * lx + ly * ly + lz * lz);
        float ndotl = 0.0f;
        if (nlen > 1e-5f && llen > 1e-5f) {
            ndotl = (nx * lx + ny * ly + nz * lz) / (nlen * llen);
            if (ndotl < 0.0f) ndotl = 0.0f;
        }
        r *= (g_gl.light_amb[0] + g_gl.light_diff[0] * ndotl);
        g *= (g_gl.light_amb[1] + g_gl.light_diff[1] * ndotl);
        b *= (g_gl.light_amb[2] + g_gl.light_diff[2] * ndotl);
    }
    g_gl.imm_verts[g_gl.imm_cnt++] = GlImmVert{x, y, z, r, g, b, g_gl.cur_a, g_gl.cur_u, g_gl.cur_v};
    if (g_gl.begin_mode == GL_TRIANGLES && g_gl.imm_cnt == 3u) {
        submit_model_tri(g_gl.imm_verts[0], g_gl.imm_verts[1], g_gl.imm_verts[2]);
        g_gl.imm_cnt = 0u;
    } else if (g_gl.begin_mode == GL_QUADS && g_gl.imm_cnt == 4u) {
        submit_model_tri(g_gl.imm_verts[0], g_gl.imm_verts[1], g_gl.imm_verts[2]);
        submit_model_tri(g_gl.imm_verts[0], g_gl.imm_verts[2], g_gl.imm_verts[3]);
        g_gl.imm_cnt = 0u;
    }
}

void glGenBuffers(GLsizei n, GLuint* buffers) {
    if (!buffers || n <= 0) return;
    GLsizei out = 0;
    for (size_t i = 0u; i < kMaxGlBuffers && out < n; ++i) {
        if (!g_gl.buffers[i].allocated) {
            g_gl.buffers[i] = GlBuffer{true, nullptr, 0u};
            buffers[out++] = static_cast<GLuint>(i + 1u);
        }
    }
}

void glBindBuffer(GLenum target, GLuint buffer) {
    if (target == GL_ARRAY_BUFFER) g_gl.bound_vbo = buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) g_gl.bound_ibo = buffer;
}

void glBufferData(GLenum target, ptrdiff_t size, const void* data, GLenum /*usage*/) {
    if (size <= 0) return;
    const uint32_t bid = (target == GL_ARRAY_BUFFER) ? g_gl.bound_vbo : g_gl.bound_ibo;
    if (bid == 0u || bid > kMaxGlBuffers) return;
    GlBuffer& bo = g_gl.buffers[bid - 1u];
    const size_t sz = (static_cast<size_t>(size) + 15u) & ~size_t{15u};
    if (!bo.ptr || bo.size < sz) {
        if (g_vbo_arena_used + sz > kVboArenaBytes) return;
        bo.ptr = g_vbo_arena + g_vbo_arena_used;
        bo.size = sz;
        g_vbo_arena_used += sz;
    }
    if (data) {
        const auto* src = static_cast<const uint8_t*>(data);
        for (size_t i = 0u; i < static_cast<size_t>(size); ++i) bo.ptr[i] = src[i];
    }
}

void glEnableClientState(GLenum array) {
    if (array == GL_VERTEX_ARRAY)             g_gl.va_pos_en = true;
    else if (array == GL_COLOR_ARRAY)         g_gl.va_col_en = true;
    else if (array == GL_TEXTURE_COORD_ARRAY) g_gl.va_uv_en  = true;
}

void glDisableClientState(GLenum array) {
    if (array == GL_VERTEX_ARRAY)             g_gl.va_pos_en = false;
    else if (array == GL_COLOR_ARRAY)         g_gl.va_col_en = false;
    else if (array == GL_TEXTURE_COORD_ARRAY) g_gl.va_uv_en  = false;
}

void glVertexPointer(GLint size, GLsizei stride, const void* ptr) {
    g_gl.va_pos_sz = size; g_gl.va_pos_stride = stride; g_gl.va_pos_ptr = ptr;
}

void glColorPointer(GLint size, GLsizei stride, const void* ptr) {
    g_gl.va_col_sz = size; g_gl.va_col_stride = stride; g_gl.va_col_ptr = ptr;
}

void glTexCoordPointer(GLint size, GLsizei stride, const void* ptr) {
    g_gl.va_uv_sz = size; g_gl.va_uv_stride = stride; g_gl.va_uv_ptr = ptr;
}

namespace {

const uint8_t* resolve_vbo_ptr(const void* ptr) {
    if (g_gl.bound_vbo > 0u && g_gl.bound_vbo <= kMaxGlBuffers && g_gl.buffers[g_gl.bound_vbo - 1u].ptr) {
        return g_gl.buffers[g_gl.bound_vbo - 1u].ptr + reinterpret_cast<uintptr_t>(ptr);
    }
    return reinterpret_cast<const uint8_t*>(ptr);
}

GlImmVert fetch_va_vert(GLint idx) {
    const uint8_t* pbase = resolve_vbo_ptr(g_gl.va_pos_ptr);
    const size_t ps = g_gl.va_pos_stride ? static_cast<size_t>(g_gl.va_pos_stride)
                                         : static_cast<size_t>(g_gl.va_pos_sz) * sizeof(float);
    const auto* pf = reinterpret_cast<const float*>(pbase + static_cast<size_t>(idx) * ps);
    GlImmVert v{pf[0], pf[1], (g_gl.va_pos_sz >= 3) ? pf[2] : 0.0f,
                g_gl.cur_r, g_gl.cur_g, g_gl.cur_b, g_gl.cur_a, g_gl.cur_u, g_gl.cur_v};
    if (g_gl.va_col_en && (g_gl.va_col_ptr || g_gl.bound_vbo != 0u)) {
        const uint8_t* cbase = resolve_vbo_ptr(g_gl.va_col_ptr);
        const size_t cs = g_gl.va_col_stride ? static_cast<size_t>(g_gl.va_col_stride)
                                             : static_cast<size_t>(g_gl.va_col_sz) * sizeof(float);
        const auto* cf = reinterpret_cast<const float*>(cbase + static_cast<size_t>(idx) * cs);
        v.r = cf[0]; v.g = cf[1]; v.b = cf[2];
        if (g_gl.va_col_sz >= 4) v.a = cf[3];
    }
    if (g_gl.va_uv_en && (g_gl.va_uv_ptr || g_gl.bound_vbo != 0u)) {
        const uint8_t* ubase = resolve_vbo_ptr(g_gl.va_uv_ptr);
        const size_t us = g_gl.va_uv_stride ? static_cast<size_t>(g_gl.va_uv_stride)
                                            : static_cast<size_t>(g_gl.va_uv_sz) * sizeof(float);
        const auto* uf = reinterpret_cast<const float*>(ubase + static_cast<size_t>(idx) * us);
        v.u = uf[0]; v.v = uf[1];
    }
    return v;
}

bool str_contains(const char* hay, const char* needle) {
    if (!hay || !needle) return false;
    for (size_t i = 0u; hay[i] != '\0'; ++i) {
        size_t j = 0u;
        while (needle[j] != '\0' && hay[i + j] == needle[j]) ++j;
        if (needle[j] == '\0') return true;
    }
    return false;
}

} // namespace

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (!g_gl.ready || !g_gl.va_pos_en || (!g_gl.va_pos_ptr && g_gl.bound_vbo == 0u) || count < 3) return;
    if (mode == GL_TRIANGLES) {
        for (GLint i = 0; i + 2 < count; i += 3) {
            submit_model_tri(fetch_va_vert(first + i), fetch_va_vert(first + i + 1), fetch_va_vert(first + i + 2));
        }
    } else if (mode == GL_TRIANGLE_STRIP) {
        for (GLint i = 0; i + 2 < count; ++i) {
            if ((i & 1) == 0) submit_model_tri(fetch_va_vert(first + i), fetch_va_vert(first + i + 1), fetch_va_vert(first + i + 2));
            else              submit_model_tri(fetch_va_vert(first + i + 1), fetch_va_vert(first + i), fetch_va_vert(first + i + 2));
        }
    } else if (mode == GL_TRIANGLE_FAN) {
        const GlImmVert v0 = fetch_va_vert(first);
        for (GLint i = 1; i + 1 < count; ++i) {
            submit_model_tri(v0, fetch_va_vert(first + i), fetch_va_vert(first + i + 1));
        }
    }
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    if (!g_gl.ready || !g_gl.va_pos_en || (!g_gl.va_pos_ptr && g_gl.bound_vbo == 0u) || count < 3) return;
    const uint8_t* ibase = (g_gl.bound_ibo > 0u && g_gl.bound_ibo <= kMaxGlBuffers && g_gl.buffers[g_gl.bound_ibo - 1u].ptr)
        ? (g_gl.buffers[g_gl.bound_ibo - 1u].ptr + reinterpret_cast<uintptr_t>(indices))
        : reinterpret_cast<const uint8_t*>(indices);
    if (!ibase) return;
    auto get_idx = [&](GLsizei i) -> GLint {
        if (type == GL_UNSIGNED_INT) return static_cast<GLint>(reinterpret_cast<const uint32_t*>(ibase)[i]);
        return static_cast<GLint>(reinterpret_cast<const uint16_t*>(ibase)[i]);
    };
    if (mode == GL_TRIANGLES) {
        for (GLsizei i = 0; i + 2 < count; i += 3) {
            submit_model_tri(fetch_va_vert(get_idx(i)), fetch_va_vert(get_idx(i + 1)), fetch_va_vert(get_idx(i + 2)));
        }
    } else if (mode == GL_TRIANGLE_STRIP) {
        for (GLsizei i = 0; i + 2 < count; ++i) {
            if ((i & 1) == 0) submit_model_tri(fetch_va_vert(get_idx(i)), fetch_va_vert(get_idx(i + 1)), fetch_va_vert(get_idx(i + 2)));
            else              submit_model_tri(fetch_va_vert(get_idx(i + 1)), fetch_va_vert(get_idx(i)), fetch_va_vert(get_idx(i + 2)));
        }
    } else if (mode == GL_TRIANGLE_FAN) {
        const GlImmVert v0 = fetch_va_vert(get_idx(0));
        for (GLsizei i = 1; i + 1 < count; ++i) {
            submit_model_tri(v0, fetch_va_vert(get_idx(i)), fetch_va_vert(get_idx(i + 1)));
        }
    }
}

GLuint glCreateShader(GLenum type) {
    for (size_t i = 0u; i < kMaxGlShaders; ++i) {
        if (!g_gl.shaders[i].allocated) {
            g_gl.shaders[i] = GlShader{};
            g_gl.shaders[i].allocated = true;
            g_gl.shaders[i].type = type;
            return static_cast<GLuint>(i + 1u);
        }
    }
    return 0u;
}

void glShaderSource(GLuint shader, GLsizei count, const char* const* strings, const GLint* /*lengths*/) {
    if (shader == 0u || shader > kMaxGlShaders || !strings || count <= 0) return;
    GlShader& sh = g_gl.shaders[shader - 1u];
    sh.uses_tex = false;
    sh.invert_rgb = false;
    for (GLsizei i = 0; i < count; ++i) {
        if (str_contains(strings[i], "texture2D") || str_contains(strings[i], "sampler2D")) sh.uses_tex = true;
        if (str_contains(strings[i], "1.0 -")) sh.invert_rgb = true;
    }
}

void glCompileShader(GLuint shader) {
    if (shader == 0u || shader > kMaxGlShaders) return;
    GlShader& sh = g_gl.shaders[shader - 1u];
    gpu::core::ir::IrModule mod{};
    const gpu::core::FixedFuncKey key{true, sh.uses_tex, true, true};
    if (sh.type == GL_VERTEX_SHADER) {
        gpu::core::ir::lower_fixed_func_vs(key, mod);
    } else {
        gpu::core::ir::lower_fixed_func_fs(key, mod);
        if (sh.invert_rgb && mod.inst_count > 0u) {
            // Replace final StoreOut value with (1.0 - val) in GfxIr!
            const uint16_t last = static_cast<uint16_t>(mod.inst_count - 1u);
            if (mod.insts[last].op == gpu::core::ir::IrOp::kStoreOut) {
                const uint16_t orig = mod.insts[last].src[0];
                const uint8_t slot = mod.insts[last].slot;
                mod.inst_count = last;
                const uint16_t one = mod.emit_const(1.0f, 1.0f, 1.0f, 1.0f);
                const uint16_t inv = mod.emit_binop(gpu::core::ir::IrOp::kSub, one, orig);
                mod.emit_store_out(slot, inv);
            }
        }
    }
    gpu::core::ir::optimize(mod);
    sh.tgsi_len = gpu::core::ir::emit_tgsi(mod, sh.tgsi, sizeof(sh.tgsi));
    sh.compiled = (sh.tgsi_len > 0u);
}

GLuint glCreateProgram() {
    for (size_t i = 0u; i < kMaxGlPrograms; ++i) {
        if (!g_gl.programs[i].allocated) {
            g_gl.programs[i] = GlProgram{true, false, 0u, 0u, 0u};
            return static_cast<GLuint>(i + 1u);
        }
    }
    return 0u;
}

void glAttachShader(GLuint program, GLuint shader) {
    if (program == 0u || program > kMaxGlPrograms || shader == 0u || shader > kMaxGlShaders) return;
    GlProgram& pr = g_gl.programs[program - 1u];
    if (g_gl.shaders[shader - 1u].type == GL_VERTEX_SHADER) pr.vs_id = shader;
    else pr.fs_id = shader;
}

void glLinkProgram(GLuint program) {
    if (program == 0u || program > kMaxGlPrograms) return;
    GlProgram& pr = g_gl.programs[program - 1u];
    if (pr.fs_id > 0u && pr.fs_id <= kMaxGlShaders && g_gl.shaders[pr.fs_id - 1u].compiled) {
        const GlShader& fs = g_gl.shaders[pr.fs_id - 1u];
        const uint32_t gpu_id = g_gl.next_gpu_shader_id++;
        const uint32_t twords = static_cast<uint32_t>((fs.tgsi_len + 3u) / 4u);
        flush_tris();
        cs_reserve((4u + twords) * 4u);
        cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dCreateShader, static_cast<uint16_t>(4u + twords)));
        cs_push(gpu_id);
        cs_push(1u); // fragment stage
        cs_push(static_cast<uint32_t>(fs.tgsi_len));
        for (uint32_t w = 0u; w < twords; ++w) {
            uint32_t v = 0u;
            for (uint32_t b = 0u; b < 4u; ++b) {
                const size_t idx = static_cast<size_t>(w) * 4u + b;
                if (idx < fs.tgsi_len) v |= static_cast<uint32_t>(static_cast<uint8_t>(fs.tgsi[idx])) << (b * 8u);
            }
            cs_push(v);
        }
        flush_cs();
        pr.gpu_fs_id = gpu_id;
        pr.linked = true;
    }
}

void glUseProgram(GLuint program) {
    flush_tris();
    g_gl.active_prog = program;
    uint32_t gpu_id = 0u;
    if (program > 0u && program <= kMaxGlPrograms && g_gl.programs[program - 1u].linked) {
        gpu_id = g_gl.programs[program - 1u].gpu_fs_id;
    }
    cs_reserve(12u);
    cs_push(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dBindShader, 3u));
    cs_push(1u);
    cs_push(gpu_id);
}
