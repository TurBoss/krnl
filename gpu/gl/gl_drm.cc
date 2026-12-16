// OpenGL client DRM transport: requests and command stream submission through the shared memory window
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gl/gl_int.h"

namespace glint {

bool drm_call(const abi::DrmReq& req, abi::DrmResp* resp_out) {
    GlContext& g = ctx();
    const auto* rb = reinterpret_cast<const uint8_t*>(&req);
    for (size_t i = 0; i < sizeof(req); ++i) g.shm_buf[i] = static_cast<char>(rb[i]);
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(g.drm_fd), 0, sizeof(req), 0, 10);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = static_cast<uint32_t>(g.shm_id);
    int32_t wres = abi::kErrAgain;
    while (wres == abi::kErrAgain) wres = usr::ring_call(g.ring, wr);
    if (wres < 0) return false;
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(g.drm_fd), 0, sizeof(abi::DrmResp), 0, 11);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = static_cast<uint32_t>(g.shm_id);
    int32_t rres = abi::kErrAgain;
    while (rres == abi::kErrAgain) rres = usr::ring_call(g.ring, rd);
    if (rres < static_cast<int32_t>(sizeof(abi::DrmResp))) return false;
    if (resp_out) {
        auto* db = reinterpret_cast<uint8_t*>(resp_out);
        for (size_t i = 0; i < sizeof(abi::DrmResp); ++i) db[i] = static_cast<uint8_t>(g.shm_buf[i]);
        return resp_out->status == 0;
    }
    return true;
}

bool drm_submit_cs(const uint8_t* cs, size_t cs_bytes) {
    GlContext& g = ctx();
    if (cs_bytes == 0u || sizeof(abi::DrmReq) + cs_bytes > kGlShmBytes) return false;
    abi::DrmReq req{};
    req.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit);
    req.cs_bytes = static_cast<uint32_t>(cs_bytes);
    const auto* rb = reinterpret_cast<const uint8_t*>(&req);
    for (size_t i = 0; i < sizeof(req); ++i) g.shm_buf[i] = static_cast<char>(rb[i]);
    if (cs != reinterpret_cast<const uint8_t*>(g.shm_buf + sizeof(req))) {
        const auto* src = reinterpret_cast<const uint32_t*>(cs);
        auto* dst = reinterpret_cast<uint32_t*>(g.shm_buf + sizeof(req));
        const size_t n32 = cs_bytes >> 2;
        for (size_t i = 0; i < n32; ++i) dst[i] = src[i];
        for (size_t i = n32 << 2; i < cs_bytes; ++i) g.shm_buf[sizeof(req) + i] = static_cast<char>(cs[i]);
    }
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(g.drm_fd),
                                0, static_cast<uint32_t>(sizeof(req) + cs_bytes), 0, 12);
    wr.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
    wr.aux[0] = static_cast<uint32_t>(g.shm_id);
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(g.ring, wr);
    if (r < 0) return false;
    ++g.submissions;
    return true;
}

void flush_cs() {
    GlContext& g = ctx();
    if (g.imm_pending) glsl_imm_flush();
    if (g.cs_pos == 0u) return;
    if (!drm_submit_cs(cs_buf(), g.cs_pos)) set_err(GL_INVALID_OPERATION);
    g.cs_pos = 0u;
}

void cs_reserve(size_t bytes) {
    if (ctx().imm_pending) glsl_imm_flush();
    if (ctx().cs_pos + bytes > kGlCsBytes) flush_cs();
}

void cs_push(uint32_t v) {
    GlContext& g = ctx();
    if (g.imm_pending) glsl_imm_flush();
    abi::wr_le32(cs_buf() + g.cs_pos, v);
    g.cs_pos += 4u;
}

} // namespace glint
