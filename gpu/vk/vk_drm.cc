// libvk transport: /dev/dri/card0 requests through a shared memory window
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vk/vk_int.h"
#include "common/ring_client.h"
#include "usr/usr.h"

namespace vki {

namespace {

constexpr size_t kShmBytes = 64u * 1024u;

struct Transport {
    uint32_t refs = 0;
    abi::IoRing ring{};
    bool ring_ready = false;
    int32_t fd = -1, shm_id = -1;
    uint8_t* shm = nullptr;
    Conn conn;
};
Transport g_tp;

int32_t ring_retry(const abi::Sqe& s) {
    int32_t r = usr::ring_call(g_tp.ring, s);
    while (r == abi::kErrAgain) r = usr::ring_call(g_tp.ring, s);
    return r;
}

void teardown() {
    if (g_tp.fd >= 0) ring_retry(usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(g_tp.fd), 0, 0, 0, 205));
    if (g_tp.shm_id > 0) usr::shm_unmap(g_tp.ring, static_cast<uint32_t>(g_tp.shm_id));
    g_tp.fd = g_tp.shm_id = -1;
    g_tp.shm = nullptr;
}

} // namespace

bool drm_call(const abi::DrmReq& req, abi::DrmResp* out) {
    if (g_tp.fd < 0 || !g_tp.shm) return false;
    __builtin_memcpy(g_tp.shm, &req, sizeof(req));
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(g_tp.fd), 0, sizeof(req), 0, 201);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = static_cast<uint32_t>(g_tp.shm_id);
    if (ring_retry(wr) < 0) return false;
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(g_tp.fd), 0, sizeof(abi::DrmResp), 0, 202);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = static_cast<uint32_t>(g_tp.shm_id);
    if (ring_retry(rd) < static_cast<int32_t>(sizeof(abi::DrmResp))) return false;
    abi::DrmResp r;
    __builtin_memcpy(&r, g_tp.shm, sizeof(r));
    if (out) *out = r;
    return r.status == 0;
}

uint8_t* drm_shm(uint32_t& shm_id, size_t& bytes) {
    shm_id = static_cast<uint32_t>(g_tp.shm_id);
    bytes = kShmBytes;
    return g_tp.shm;
}

bool drm_open(Conn& c) {
    if (g_tp.refs) {
        ++g_tp.refs;
        c = g_tp.conn;
        return true;
    }
    if (!g_tp.ring_ready) {
        usr::ring_init(g_tp.ring);
        usr::init_heap(&g_tp.ring);
        g_tp.ring_ready = true;
    }
    const int32_t id = usr::ring_call(g_tp.ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kShmBytes, 0, 200));
    const uintptr_t va = id > 0 ? usr::shm_map(g_tp.ring, static_cast<uint32_t>(id), kShmBytes) : 0;
    if (!va) {
        if (id > 0) usr::shm_unmap(g_tp.ring, static_cast<uint32_t>(id));
        return false;
    }
    g_tp.shm_id = id;
    g_tp.shm = reinterpret_cast<uint8_t*>(va);
    int32_t fd = usr::p9_open(g_tp.ring, "/dev/dri/card0", abi::kOpenRead | abi::kOpenWrite);
    while (fd == abi::kErrAgain) fd = usr::p9_open(g_tp.ring, "/dev/dri/card0", abi::kOpenRead | abi::kOpenWrite);
    if (fd < 0) return teardown(), false;
    g_tp.fd = fd;

    Conn n;
    abi::DrmReq q{};
    q.op = static_cast<uint32_t>(abi::DrmOp::kGetResources);
    abi::DrmResp r{};
    if (!drm_call(q, &r)) return teardown(), false;
    n.width = r.width, n.height = r.height, n.caps = r.caps, n.vram_bytes = r.size;
    for (size_t i = 0; i + 1 < sizeof(n.driver); ++i) n.driver[i] = r.driver[i];
    if (n.caps & abi::kDrmCapPipe) {
        abi::DrmReq pc{};
        pc.op = static_cast<uint32_t>(abi::DrmOp::kPipeCaps);
        pc.cs_shm_id = static_cast<uint32_t>(g_tp.shm_id);
        pc.cs_shm_off = sizeof(abi::DrmReq);
        pc.cs_bytes = sizeof(abi::PipeCaps);
        if (drm_call(pc, nullptr)) __builtin_memcpy(&n.pipe, g_tp.shm + sizeof(abi::DrmReq), sizeof(n.pipe));
    }
    g_tp.conn = n;
    g_tp.refs = 1;
    c = n;
    return true;
}

void drm_close() {
    if (g_tp.refs && --g_tp.refs == 0) teardown();
}

} // namespace vki
