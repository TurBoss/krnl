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
    if (cs != reinterpret_cast<const uint8_t*>(g.shm_buf + sizeof(req))) __builtin_memcpy(g.shm_buf + sizeof(req), cs, cs_bytes);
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

uint8_t* upload_cs(size_t want, size_t& avail) {
    GlContext& g = ctx();
    flush_cs();
    constexpr size_t kMin = 256u * 1024u, kCap = abi::kDrmShmMaxBytes;
    const size_t need = sizeof(abi::DrmReq) + want;
    if (need > kCap) return nullptr;
    if (g.up_bytes < need) {
        size_t sz = g.up_bytes ? g.up_bytes * 2u : kMin;
        while (sz < need) sz *= 2u;
        if (sz > kCap) sz = kCap;
        const int32_t id = usr::ring_call(g.ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(sz), 0, 13));
        const uintptr_t va = id > 0 ? usr::shm_map(g.ring, static_cast<uint32_t>(id), static_cast<uint32_t>(sz)) : 0;
        if (!va) {
            if (id > 0) usr::shm_unmap(g.ring, static_cast<uint32_t>(id));
            return nullptr;
        }
        if (g.up_id > 0) { // the server maps each SHM it saw until told otherwise
            abi::DrmReq r{};
            r.op = static_cast<uint32_t>(abi::DrmOp::kShmRelease);
            r.cs_shm_id = static_cast<uint32_t>(g.up_id);
            (void)drm_call(r, nullptr);
            usr::shm_unmap(g.ring, static_cast<uint32_t>(g.up_id));
        }
        g.up_id = id, g.up_buf = reinterpret_cast<char*>(va), g.up_bytes = sz;
    }
    avail = g.up_bytes - sizeof(abi::DrmReq);
    return reinterpret_cast<uint8_t*>(g.up_buf + sizeof(abi::DrmReq));
}

bool upload_submit(size_t cs_bytes) {
    GlContext& g = ctx();
    if (!cs_bytes) return true;
    abi::DrmReq req{};
    req.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit);
    req.cs_bytes = static_cast<uint32_t>(cs_bytes);
    __builtin_memcpy(g.up_buf, &req, sizeof(req));
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(g.drm_fd), 0,
                                static_cast<uint32_t>(sizeof(req) + cs_bytes), 0, 14);
    wr.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
    wr.aux[0] = static_cast<uint32_t>(g.up_id);
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(g.ring, wr);
    ++g.submissions;
    if (r < 0) set_err(GL_OUT_OF_MEMORY);
    return r >= 0;
}

void flush_cs() {
    GlContext& g = ctx();
    if (g.imm_pending) glsl_flush_pending();
    if (g.cs_pos == 0u) return;
    if (!drm_submit_cs(cs_buf(), g.cs_pos)) set_err(GL_INVALID_OPERATION);
    g.cs_pos = 0u;
}

void cs_reserve(size_t bytes) {
    GlContext& g = ctx();
    if (g.imm_pending) glsl_flush_pending();
    if (g.cs_pos + bytes > kGlCsBytes) flush_cs();
}

void cs_push(uint32_t v) {
    GlContext& g = ctx();
    abi::wr_le32(cs_buf() + g.cs_pos, v);
    g.cs_pos += 4u;
}

} // namespace glint
