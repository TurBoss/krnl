// Direct /dev/drm0 3D Gouraud and textured cube demo application
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/drm.h"
#include "abi/endian.h"
#include "abi/input.h"
#include "common/math.h"
#include "common/ring_client.h"

namespace {

uintptr_t shm_va() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x0000001000120000ULL;
#else
    return 0x10120000U;
#endif
}

bool drm_call(abi::IoRing& ring, int32_t drm_fd, uint32_t shm_id, char* shm_buf,
              const abi::DrmReq& req, abi::DrmResp* resp_out) {
    const auto* rb = reinterpret_cast<const uint8_t*>(&req);
    for (size_t i = 0; i < sizeof(req); ++i) shm_buf[i] = static_cast<char>(rb[i]);
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(drm_fd),
                                0, sizeof(req), 0, 10);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = shm_id;
    int32_t wres = abi::kErrAgain;
    while (wres == abi::kErrAgain) wres = usr::ring_call(ring, wr);
    if (wres < 0) return false;
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(drm_fd),
                                0, sizeof(abi::DrmResp), 0, 11);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = shm_id;
    int32_t rres = abi::kErrAgain;
    while (rres == abi::kErrAgain) rres = usr::ring_call(ring, rd);
    if (rres < static_cast<int32_t>(sizeof(abi::DrmResp))) return false;
    if (resp_out) {
        auto* db = reinterpret_cast<uint8_t*>(resp_out);
        for (size_t i = 0; i < sizeof(abi::DrmResp); ++i) db[i] = static_cast<uint8_t>(shm_buf[i]);
        return resp_out->status == 0;
    }
    return true;
}

bool drm_submit_cs(abi::IoRing& ring, int32_t drm_fd, uint32_t shm_id, char* shm_buf,
                   const uint8_t* cs, size_t cs_bytes) {
    if (sizeof(abi::DrmReq) + cs_bytes > 4096u) return false;
    abi::DrmReq req{};
    req.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit);
    req.cs_bytes = static_cast<uint32_t>(cs_bytes);
    const auto* rb = reinterpret_cast<const uint8_t*>(&req);
    for (size_t i = 0; i < sizeof(req); ++i) shm_buf[i] = static_cast<char>(rb[i]);
    for (size_t i = 0; i < cs_bytes; ++i) shm_buf[sizeof(req) + i] = static_cast<char>(cs[i]);
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(drm_fd),
                                0, static_cast<uint32_t>(sizeof(req) + cs_bytes), 0, 12);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = shm_id;
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(ring, wr);
    if (r < 0) return false;
    // Wait for gpu-srv to finish consuming shm_buf before the caller overwrites it
    // (kWrite with kSqeFlagShm is async fire-and-forget).
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(drm_fd),
                                0, sizeof(abi::DrmResp), 0, 13);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = shm_id;
    int32_t rr = abi::kErrAgain;
    while (rr == abi::kErrAgain) rr = usr::ring_call(ring, rd);
    return rr >= static_cast<int32_t>(sizeof(abi::DrmResp));
}

void log_str(abi::IoRing& ring, int32_t cons_fd, const char* s) {
    if (cons_fd < 0) return;
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cons_fd),
                                       reinterpret_cast<uintptr_t>(s),
                                       static_cast<uint32_t>(usr::cstr_len(s)), 0, 14));
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 4096, 0, 1));
    char* shm_buf = reinterpret_cast<char*>(shm_va());
    if (shm_id <= 0 ||
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id),
                                           shm_va(), 4096, 0, 2)) != 0) {
        usr::queue_exit(ring, 1);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    // Parse optional frame count or "--once" from /proc/args.
    uint32_t max_frames = 300u;
    bool once_mode = false;
    {
        const int32_t afd = usr::p9_open(ring, "/proc/args", abi::kOpenRead);
        if (afd >= 0) {
            char abuf[96]{};
            const int32_t an = usr::p9_read(ring, afd, abuf, sizeof(abuf) - 1);
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(afd), 0, 0, 0, 3));
            if (an > 0) {
                abuf[an] = '\0';
                for (int32_t i = 0; i < an; ++i) {
                    if (abuf[i] == '-' && abuf[i + 1] == '-' && abuf[i + 2] == 'o') {
                        once_mode = true;
                        max_frames = 1u;
                        break;
                    }
                    if (abuf[i] == ' ' && abuf[i + 1] >= '0' && abuf[i + 1] <= '9') {
                        uint32_t v = 0;
                        int32_t p = i + 1;
                        while (abuf[p] >= '0' && abuf[p] <= '9') {
                            v = v * 10u + static_cast<uint32_t>(abuf[p++] - '0');
                        }
                        if (v > 0) max_frames = v;
                        break;
                    }
                }
            }
        }
    }

    int32_t cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);
    while (cons_fd == abi::kErrAgain) cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);

    int32_t drm_fd = usr::p9_open(ring, "/dev/dri/card0", abi::kOpenRead | abi::kOpenWrite);
    while (drm_fd == abi::kErrAgain) drm_fd = usr::p9_open(ring, "/dev/dri/card0", abi::kOpenRead | abi::kOpenWrite);
    if (drm_fd < 0) {
        log_str(ring, cons_fd, "[tri3d] cannot open /dev/dri/card0\n");
        usr::queue_exit(ring, 2);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    abi::DrmReq q{};
    q.op = static_cast<uint32_t>(abi::DrmOp::kGetResources);
    abi::DrmResp res{};
    if (!drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, q, &res) ||
        res.width == 0 || res.height == 0) {
        log_str(ring, cons_fd, "[tri3d] DRM GetResources failed\n");
        usr::queue_exit(ring, 3);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    const uint32_t W = res.width;
    const uint32_t H = res.height;
    const uint32_t cx = W / 2u;
    const uint32_t cy = H / 2u;
    const int32_t  rad1 = static_cast<int32_t>((H < W ? H : W) * 38u / 100u);
    const int32_t  rad2 = static_cast<int32_t>((H < W ? H : W) * 26u / 100u);
    const int32_t  rad3 = static_cast<int32_t>((H < W ? H : W) * 14u / 100u);
    const int32_t  orb  = static_cast<int32_t>((H < W ? H : W) * 32u / 100u);

    // Allocate primary scanout BO + double-buffer backbuffer BO + 16-bit Z-buffer BO in VRAM.
    uint32_t bo[2] = {abi::kDrmHandleScanout, abi::kDrmHandleScanout}, z_bo = 0u, tex_bo = 0u;
    bool double_buf = false;
    {
        abi::DrmReq gc{};
        gc.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
        gc.flags = abi::kGemFlagScanout | abi::kGemFlagVram;
        gc.width = W;
        gc.height = H;
        gc.bpp = 32;
        abi::DrmResp r0{};
        if (drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, gc, &r0) && r0.handle != 0) {
            bo[0] = r0.handle;
            bo[1] = r0.handle;
            gc.flags = abi::kGemFlagVram;
            abi::DrmResp r1{};
            if (drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, gc, &r1) && r1.handle != 0) {
                bo[1] = r1.handle;
                double_buf = true;
            }
        }
        // Allocate 16-bit hardware/software depth (Z) buffer BO.
        abi::DrmReq zgc{};
        zgc.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
        zgc.flags = abi::kGemFlagVram | abi::kGemFlagDepth;
        zgc.width = W;
        zgc.height = H;
        zgc.bpp = 16u;
        abi::DrmResp zr{};
        if (drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, zgc, &zr) && zr.handle != 0) {
            z_bo = zr.handle;
        }
        // Allocate 64x64x32 VRAM texture BO and upload procedural crate/checkerboard texture.
        abi::DrmReq tgc{};
        tgc.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
        tgc.flags = abi::kGemFlagVram;
        tgc.width = 64u;
        tgc.height = 64u;
        tgc.bpp = 32u;
        abi::DrmResp tr{};
        if (drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, tgc, &tr) && tr.handle != 0) {
            tex_bo = tr.handle;
            for (uint32_t strip_y = 0; strip_y < 64u; strip_y += 4u) {
                uint8_t tcs[(6u + 64u * 4u) * 4u];
                abi::wr_le32(tcs + 0u,  abi::gpu_cmd_hdr(abi::GpuCmdOp::kTexUpload, 6u + 64u * 4u));
                abi::wr_le32(tcs + 4u,  tex_bo);
                abi::wr_le32(tcs + 8u,  0u);
                abi::wr_le32(tcs + 12u, strip_y);
                abi::wr_le32(tcs + 16u, 64u);
                abi::wr_le32(tcs + 20u, 4u);
                size_t tp = 24u;
                for (uint32_t ry = 0; ry < 4u; ++ry) {
                    const uint32_t ty = strip_y + ry;
                    for (uint32_t tx = 0; tx < 64u; ++tx) {
                        uint32_t px = 0x00FFFFFFu;
                        const bool border = (tx < 4u || tx >= 60u || ty < 4u || ty >= 60u);
                        const bool inner  = (tx < 7u || tx >= 57u || ty < 7u || ty >= 57u);
                        const bool diag   = ((tx + ty >= 61u && tx + ty <= 66u) ||
                                             (tx >= ty && tx - ty <= 2u) || (ty > tx && ty - tx <= 2u));
                        if (border) {
                            px = 0x00E8B838u; // gold metallic frame
                        } else if (inner) {
                            px = 0x00303848u; // dark bevel
                        } else if (diag) {
                            px = 0x0028E0FFu; // bright cyan cross-brace
                        } else {
                            const bool chk = (((tx >> 3) ^ (ty >> 3)) & 1u) != 0u;
                            px = chk ? 0x00D85030u : 0x002858B8u; // warm orange / cobalt checker
                        }
                        abi::wr_le32(tcs + tp, 0xFF000000u | px);
                        tp += 4u;
                    }
                }
                drm_submit_cs(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, tcs, tp);
            }
        }
    }

    {
        char msg[128]{};
        size_t p = usr::append_str(msg, 0, "[tri3d] drv=");
        p = usr::append_str(msg, p, res.driver);
        p = usr::append_str(msg, p, " ");
        p = usr::append_uint(msg, p, W);
        msg[p++] = 'x';
        p = usr::append_uint(msg, p, H);
        p = usr::append_str(msg, p, "x32 hw3d=");
        p = usr::append_uint(msg, p, (res.caps & abi::kDrmCap3dAccel) ? 1u : 0u);
        p = usr::append_str(msg, p, " dblbuf=");
        p = usr::append_uint(msg, p, double_buf ? 1u : 0u);
        p = usr::append_str(msg, p, " zbuf=");
        p = usr::append_uint(msg, p, z_bo ? 1u : 0u);
        p = usr::append_str(msg, p, " tex=");
        p = usr::append_uint(msg, p, tex_bo ? 1u : 0u);
        p = usr::append_str(msg, p, " frames=");
        p = usr::append_uint(msg, p, max_frames);
        msg[p++] = '\n';
        msg[p] = '\0';
        log_str(ring, cons_fd, msg);
    }

    int32_t kfd = once_mode ? -1 : usr::p9_open(ring, "/dev/kbd", abi::kOpenRead);
    while (!once_mode && kfd == abi::kErrAgain) kfd = usr::p9_open(ring, "/dev/kbd", abi::kOpenRead);

    auto read_ticks = [&]() -> uint32_t {
        uint32_t tv = 0;
        const int32_t tfd = usr::p9_open(ring, "/dev/ticks", abi::kOpenRead);
        if (tfd >= 0) {
            usr::p9_read(ring, tfd, &tv, sizeof(tv));
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(tfd), 0, 0, 0, 19));
        }
        return tv;
    };
    const uint32_t t_start = read_ticks();
    uint32_t cur_buf = double_buf ? 1u : 0u, rendered = 0u;

    for (uint32_t frame = 0; frame < max_frames; ++frame) {
        const uint32_t target = bo[cur_buf];
        uint8_t cs[1280];
        size_t pos = 0;
        auto push_u32 = [&](uint32_t v) { abi::wr_le32(cs + pos, v); pos += 4u; };
        auto push_vtx_z = [&](int32_t x, int32_t y, int32_t z, uint32_t rgb) {
            push_u32(static_cast<uint32_t>(x));
            push_u32(static_cast<uint32_t>(y));
            push_u32(static_cast<uint32_t>(z));
            push_u32(rgb);
        };
        auto push_tex_vtx_z = [&](int32_t x, int32_t y, int32_t z, uint32_t rgb, int32_t u16, int32_t v16, int32_t q16) {
            push_u32(static_cast<uint32_t>(x));
            push_u32(static_cast<uint32_t>(y));
            push_u32(static_cast<uint32_t>(z));
            push_u32(rgb);
            push_u32(static_cast<uint32_t>(u16));
            push_u32(static_cast<uint32_t>(v16));
            push_u32(static_cast<uint32_t>(q16));
        };

        // 1. Clear backbuffer to deep space navy + clear 16-bit depth buffer to 0xFFFF (far).
        push_u32(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dClear, 3u));
        push_u32(target);
        push_u32(0x00080C18u);

        if (z_bo != 0u) {
            push_u32(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dClearDepth, 3u));
            push_u32(z_bo);
            push_u32(0xFFFFu);
            push_u32(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dSetState, 3u));
            push_u32(z_bo);
            push_u32(abi::k3dStateDepthTest | abi::k3dStateDepthWrite);
        }

        // 2. Submit 3 spinning Gouraud-shaded colored triangles with real 3D Z-buffer depths.
        push_u32(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dDrawTrisZ, 3u + 3u * 12u));
        push_u32(target);
        push_u32(3u);

        const float fcx = static_cast<float>(cx), fcy = static_cast<float>(cy),
                    fr1 = static_cast<float>(rad1), fr2 = static_cast<float>(rad2),
                    fr3 = static_cast<float>(rad3), forb = static_cast<float>(orb),
                    t = static_cast<float>(frame);
        constexpr float kStep120 = usr::kTwoPi / 3.0f;

        // Triangle 1: large RGB rainbow rotating clockwise in the background (z ~ 52000)
        const float a1 = t * 0.045f;
        for (uint32_t k = 0; k < 3u; ++k) {
            const float ang = a1 + static_cast<float>(k) * kStep120;
            const int32_t vx = static_cast<int32_t>(fcx + fr1 * usr::cosf(ang)),
                          vy = static_cast<int32_t>(fcy + fr1 * usr::sinf(ang));
            const uint32_t col = (k == 0) ? 0x00FF2020u : (k == 1 ? 0x0020FF40u : 0x002060FFu);
            push_vtx_z(vx, vy, 52000, col);
        }

        // Triangle 2: medium CMY triangle tilted in Z (22000..44000) so it slices right through the cube!
        const float a2 = -t * 0.07f;
        for (uint32_t k = 0; k < 3u; ++k) {
            const float ang = a2 + static_cast<float>(k) * kStep120;
            const int32_t vx = static_cast<int32_t>(fcx + fr2 * usr::cosf(ang)),
                          vy = static_cast<int32_t>(fcy + fr2 * usr::sinf(ang)),
                          vz = 33000 + static_cast<int32_t>(11000.0f * usr::cosf(ang));
            const uint32_t col = (k == 0) ? 0x0000FFFFu : (k == 1 ? 0x00FF00FFu : 0x00FFFF00u);
            push_vtx_z(vx, vy, vz, col);
        }

        // Triangle 3: orbiting gold/violet/aqua triangle orbiting in Z around the cube (18000..48000)
        const float oa = t * 0.06f, ox = fcx + forb * usr::cosf(oa),
                    oy = fcy + forb * usr::sinf(oa), a3 = t * 0.12f;
        const int32_t oz = 33000 + static_cast<int32_t>(15000.0f * usr::sinf(oa));
        for (uint32_t k = 0; k < 3u; ++k) {
            const float ang = a3 + static_cast<float>(k) * kStep120;
            const int32_t vx = static_cast<int32_t>(ox + fr3 * usr::cosf(ang)),
                          vy = static_cast<int32_t>(oy + fr3 * usr::sinf(ang));
            const uint32_t col = (k == 0) ? 0x00FFD020u : (k == 1 ? 0x00A020FFu : 0x0020FFE0u);
            push_vtx_z(vx, vy, oz, col);
        }

        // 3. Submit spinning, perspective-projected, directional-lit, Z-buffered textured 3D cube!
        if (tex_bo != 0u) {
            static constexpr float kCubeV[8][3] = {
                {-1.0f, -1.0f, -1.0f}, { 1.0f, -1.0f, -1.0f}, { 1.0f,  1.0f, -1.0f}, {-1.0f,  1.0f, -1.0f},
                {-1.0f, -1.0f,  1.0f}, { 1.0f, -1.0f,  1.0f}, { 1.0f,  1.0f,  1.0f}, {-1.0f,  1.0f,  1.0f},
            };
            static constexpr uint8_t kCubeF[6][4] = {
                {0, 1, 2, 3}, // -Z front
                {5, 4, 7, 6}, // +Z back
                {4, 0, 3, 7}, // -X left
                {1, 5, 6, 2}, // +X right
                {4, 5, 1, 0}, // -Y top
                {3, 2, 6, 7}, // +Y bottom
            };
            static constexpr float kCubeN[6][3] = {
                { 0.0f,  0.0f, -1.0f}, { 0.0f,  0.0f,  1.0f},
                {-1.0f,  0.0f,  0.0f}, { 1.0f,  0.0f,  0.0f},
                { 0.0f, -1.0f,  0.0f}, { 0.0f,  1.0f,  0.0f},
            };

            const float rx = t * 0.031f, ry = t * 0.047f, rz = t * 0.019f;
            const float sx = usr::sinf(rx), cxr = usr::cosf(rx),
                        sy = usr::sinf(ry), cyr = usr::cosf(ry),
                        sz = usr::sinf(rz), czr = usr::cosf(rz);
            auto rot3 = [&](float x, float y, float z, float& ox3, float& oy3, float& oz3) {
                const float y1 = y * cxr - z * sx, z1 = y * sx + z * cxr;
                const float x2 = x * cyr + z1 * sy, z2 = -x * sy + z1 * cyr;
                ox3 = x2 * czr - y1 * sz;
                oy3 = x2 * sz + y1 * czr;
                oz3 = z2;
            };

            const float focal = static_cast<float>(H < W ? H : W) * 0.68f;
            int32_t px[8], py[8], pz[8], pq[8];
            for (uint32_t i = 0; i < 8u; ++i) {
                float x3 = 0.0f, y3 = 0.0f, z3 = 0.0f;
                rot3(kCubeV[i][0], kCubeV[i][1], kCubeV[i][2], x3, y3, z3);
                const float z_cam = z3 + 3.8f;
                const float inv_z = 1.0f / z_cam;
                px[i] = static_cast<int32_t>(fcx + x3 * focal * inv_z);
                py[i] = static_cast<int32_t>(fcy + y3 * focal * inv_z);
                // Map z_cam in [1.8, 5.8] -> 16-bit depth [0, 65535] (centered ~33000)
                float zn = (z_cam - 1.8f) * (65535.0f / 4.0f);
                if (zn < 0.0f) zn = 0.0f;
                if (zn > 65535.0f) zn = 65535.0f;
                pz[i] = static_cast<int32_t>(zn);
                pq[i] = static_cast<int32_t>(inv_z * 65536.0f);
            }

            const size_t cmd_hdr_pos = pos;
            push_u32(0u); // patched below with actual visible tri count
            push_u32(target);
            push_u32(tex_bo);
            push_u32(0u);
            uint32_t vis_tris = 0u;

            for (uint32_t f = 0; f < 6u; ++f) {
                const uint8_t i0 = kCubeF[f][0], i1 = kCubeF[f][1], i2 = kCubeF[f][2], i3 = kCubeF[f][3];
                const int32_t cross = (px[i1] - px[i0]) * (py[i2] - py[i0]) -
                                      (py[i1] - py[i0]) * (px[i2] - px[i0]);
                if (cross <= 0) continue; // backface cull

                float nx = 0.0f, ny = 0.0f, nz = 0.0f;
                rot3(kCubeN[f][0], kCubeN[f][1], kCubeN[f][2], nx, ny, nz);
                float ndl = nx * 0.40f + ny * (-0.45f) + nz * (-0.79f);
                if (ndl < 0.0f) ndl = 0.0f;
                const uint32_t lit = static_cast<uint32_t>((0.38f + 0.62f * ndl) * 255.0f);
                const uint32_t rgb = (lit << 16) | (lit << 8) | lit;

                // Quad -> 2 perspective-correct Z-buffered textured triangles: (0,1,2) and (0,2,3)
                push_tex_vtx_z(px[i0], py[i0], pz[i0], rgb,     0,     0, pq[i0]);
                push_tex_vtx_z(px[i1], py[i1], pz[i1], rgb, 65536,     0, pq[i1]);
                push_tex_vtx_z(px[i2], py[i2], pz[i2], rgb, 65536, 65536, pq[i2]);

                push_tex_vtx_z(px[i0], py[i0], pz[i0], rgb,     0,     0, pq[i0]);
                push_tex_vtx_z(px[i2], py[i2], pz[i2], rgb, 65536, 65536, pq[i2]);
                push_tex_vtx_z(px[i3], py[i3], pz[i3], rgb,     0, 65536, pq[i3]);
                vis_tris += 2u;
            }
            if (vis_tris > 0u) {
                abi::wr_le32(cs + cmd_hdr_pos, abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dDrawTexTrisZ,
                                                                static_cast<uint16_t>(4u + vis_tris * 21u)));
                abi::wr_le32(cs + cmd_hdr_pos + 12u, vis_tris);
            } else {
                pos = cmd_hdr_pos;
            }
        }

        // 4. Append VBLANK-synced hardware CRTC page flip (kPresent) into the same command stream -> 1 IPC/frame!
        push_u32(abi::gpu_cmd_hdr(abi::GpuCmdOp::kPresent, 7u));
        push_u32(target);
        push_u32(0u);
        push_u32(0u);
        push_u32(0u);
        push_u32(0u);
        push_u32(abi::kPageFlipFlagVsync);

        drm_submit_cs(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, cs, pos);

        if (double_buf) cur_buf ^= 1u;
        ++rendered;

        // Check for 'q' or ESC every 8 frames to avoid per-frame hid-srv IPC overhead.
        if (kfd >= 0 && (rendered & 7u) == 0u) {
            for (size_t z = 0; z < 60; ++z) shm_buf[z] = 0;
            abi::Sqe krd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(kfd), 0, 60, 0, 20);
            krd.flags = abi::kSqeFlagShm;
            krd.aux[0] = static_cast<uint32_t>(shm_id);
            int32_t kn = abi::kErrAgain;
            while (kn == abi::kErrAgain) kn = usr::ring_call(ring, krd);
            if (kn > 0) {
                const auto* evs = reinterpret_cast<const abi::InputEvent*>(shm_buf);
                const size_t n = static_cast<size_t>(kn) / sizeof(abi::InputEvent);
                bool quit = false;
                for (size_t i = 0; i < n; ++i) {
                    if (evs[i].type == 0) break;
                    if (evs[i].type == static_cast<uint16_t>(abi::InputEvType::kKey) && evs[i].value == 1) {
                        if (evs[i].ascii == 'q' || evs[i].ascii == 'Q' || evs[i].ascii == 27 || evs[i].code == 1) {
                            quit = true;
                            break;
                        }
                    }
                }
                if (quit) break;
            }
        }
        if (!once_mode && !double_buf) {
            int32_t sr = abi::kErrAgain;
            while (sr == abi::kErrAgain) {
                sr = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 16, 21));
            }
        }
    }

    // Restore primary scanout buffer (vram_off = 0) and release GEM handles.
    {
        abi::DrmReq pf{};
        pf.op = static_cast<uint32_t>(abi::DrmOp::kPageFlip);
        pf.handle = abi::kDrmHandleScanout;
        abi::DrmResp pfr{};
        drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, pf, &pfr);

        if (tex_bo != 0u) {
            abi::DrmReq cl{};
            cl.op = static_cast<uint32_t>(abi::DrmOp::kGemClose);
            cl.handle = tex_bo;
            abi::DrmResp clr{};
            drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, cl, &clr);
        }
        if (z_bo != 0u) {
            abi::DrmReq cl{};
            cl.op = static_cast<uint32_t>(abi::DrmOp::kGemClose);
            cl.handle = z_bo;
            abi::DrmResp clr{};
            drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, cl, &clr);
        }
        if (double_buf && bo[1] != abi::kDrmHandleScanout) {
            abi::DrmReq cl{};
            cl.op = static_cast<uint32_t>(abi::DrmOp::kGemClose);
            cl.handle = bo[1];
            abi::DrmResp clr{};
            drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, cl, &clr);
        }
        if (bo[0] != abi::kDrmHandleScanout) {
            abi::DrmReq cl{};
            cl.op = static_cast<uint32_t>(abi::DrmOp::kGemClose);
            cl.handle = bo[0];
            abi::DrmResp clr{};
            drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, cl, &clr);
        }
    }

    {
        const uint32_t dt_ms = (read_ticks() - t_start) * 10u;
        const uint32_t fps = (dt_ms > 0) ? ((rendered * 1000u) / dt_ms) : 0u;
        char done[96]{};
        size_t p = usr::append_str(done, 0, "[tri3d] done rendered=");
        p = usr::append_uint(done, p, rendered);
        p = usr::append_str(done, p, " ms=");
        p = usr::append_uint(done, p, dt_ms);
        p = usr::append_str(done, p, " fps=");
        p = usr::append_uint(done, p, fps);
        done[p++] = '\n';
        done[p] = '\0';
        log_str(ring, cons_fd, done);
    }

    if (kfd >= 0) usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(kfd), 0, 0, 0, 22));
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(drm_fd), 0, 0, 0, 23));
    if (cons_fd >= 0) usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(cons_fd), 0, 0, 0, 24));
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
