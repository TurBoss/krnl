#include "abi/drm.h"
#include "abi/endian.h"
#include "abi/input.h"
#include "common/ring_client.h"

namespace {

uintptr_t shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000120000ULL;
#else
    return 0x10120000U;
#endif
}

// Quarter-wave sine table (0..64 -> 0..pi/2) in Q12 fixed point (4096 = 1.0).
constexpr int16_t kSinQ12[65] = {
       0,  101,  201,  301,  401,  501,  601,  700,
     799,  897,  995, 1092, 1189, 1285, 1380, 1474,
    1567, 1660, 1751, 1842, 1931, 2019, 2106, 2191,
    2275, 2358, 2439, 2519, 2598, 2675, 2750, 2824,
    2896, 2967, 3035, 3102, 3166, 3229, 3290, 3349,
    3406, 3461, 3513, 3564, 3612, 3659, 3703, 3745,
    3784, 3822, 3857, 3889, 3920, 3948, 3973, 3996,
    4017, 4036, 4052, 4065, 4076, 4085, 4091, 4095,
    4096,
};

int32_t isin_q12(uint32_t angle) {
    const uint32_t a = angle & 255u;
    if (a <= 64u)  return kSinQ12[a];
    if (a <= 128u) return kSinQ12[128u - a];
    if (a <= 192u) return -kSinQ12[a - 128u];
    return -kSinQ12[256u - a];
}

int32_t icos_q12(uint32_t angle) {
    return isin_q12(angle + 64u);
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

    // Allocate primary scanout BO + optional hardware double-buffer backbuffer BO in VRAM.
    uint32_t bo[2] = {abi::kDrmHandleScanout, abi::kDrmHandleScanout};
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
        p = usr::append_str(msg, p, " frames=");
        p = usr::append_uint(msg, p, max_frames);
        msg[p++] = '\n';
        msg[p] = '\0';
        log_str(ring, cons_fd, msg);
    }

    int32_t kfd = once_mode ? -1 : usr::p9_open(ring, "/dev/kbd", abi::kOpenRead);
    while (!once_mode && kfd == abi::kErrAgain) kfd = usr::p9_open(ring, "/dev/kbd", abi::kOpenRead);

    uint32_t cur_buf = double_buf ? 1u : 0u;
    uint32_t rendered = 0u;

    for (uint32_t frame = 0; frame < max_frames; ++frame) {
        const uint32_t target = bo[cur_buf];
        uint8_t cs[256];
        size_t pos = 0;
        auto push_u32 = [&](uint32_t v) { abi::wr_le32(cs + pos, v); pos += 4u; };
        auto push_vtx = [&](int32_t x, int32_t y, uint32_t rgb) {
            push_u32(static_cast<uint32_t>(x));
            push_u32(static_cast<uint32_t>(y));
            push_u32(rgb);
        };

        // 1. Clear backbuffer to deep space navy.
        push_u32(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dClear, 3u));
        push_u32(target);
        push_u32(0x00080C18u);

        // 2. Submit 3 spinning Gouraud-shaded colored triangles.
        push_u32(abi::gpu_cmd_hdr(abi::GpuCmdOp::k3dDrawTris, 3u + 3u * 9u));
        push_u32(target);
        push_u32(3u);

        // Triangle 1: large RGB rainbow rotating clockwise
        const uint32_t a1 = (frame * 2u) & 255u;
        for (uint32_t k = 0; k < 3u; ++k) {
            const uint32_t ang = (a1 + k * 85u) & 255u;
            const int32_t vx = static_cast<int32_t>(cx) + (rad1 * icos_q12(ang)) / 4096;
            const int32_t vy = static_cast<int32_t>(cy) + (rad1 * isin_q12(ang)) / 4096;
            const uint32_t col = (k == 0) ? 0x00FF2020u : (k == 1 ? 0x0020FF40u : 0x002060FFu);
            push_vtx(vx, vy, col);
        }

        // Triangle 2: medium CMY triangle counter-rotating
        const uint32_t a2 = (256u - ((frame * 3u) & 255u)) & 255u;
        for (uint32_t k = 0; k < 3u; ++k) {
            const uint32_t ang = (a2 + k * 85u) & 255u;
            const int32_t vx = static_cast<int32_t>(cx) + (rad2 * icos_q12(ang)) / 4096;
            const int32_t vy = static_cast<int32_t>(cy) + (rad2 * isin_q12(ang)) / 4096;
            const uint32_t col = (k == 0) ? 0x0000FFFFu : (k == 1 ? 0x00FF00FFu : 0x00FFFF00u);
            push_vtx(vx, vy, col);
        }

        // Triangle 3: orbiting gold/violet/aqua triangle
        const uint32_t oa = (frame * 3u) & 255u;
        const int32_t ox = static_cast<int32_t>(cx) + (orb * icos_q12(oa)) / 4096;
        const int32_t oy = static_cast<int32_t>(cy) + (orb * isin_q12(oa)) / 4096;
        const uint32_t a3 = (frame * 5u) & 255u;
        for (uint32_t k = 0; k < 3u; ++k) {
            const uint32_t ang = (a3 + k * 85u) & 255u;
            const int32_t vx = ox + (rad3 * icos_q12(ang)) / 4096;
            const int32_t vy = oy + (rad3 * isin_q12(ang)) / 4096;
            const uint32_t col = (k == 0) ? 0x00FFD020u : (k == 1 ? 0x00A020FFu : 0x0020FFE0u);
            push_vtx(vx, vy, col);
        }

        drm_submit_cs(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, cs, pos);

        // 3. Hardware CRTC page flip (VBLANK-synced on Matrox G400).
        abi::DrmReq pf{};
        pf.op = static_cast<uint32_t>(abi::DrmOp::kPageFlip);
        pf.handle = target;
        abi::DrmResp pfr{};
        drm_call(ring, drm_fd, static_cast<uint32_t>(shm_id), shm_buf, pf, &pfr);

        if (double_buf) cur_buf ^= 1u;
        ++rendered;

        // Check for 'q' or ESC to exit early.
        if (kfd >= 0) {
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
        char done[64]{};
        size_t p = usr::append_str(done, 0, "[tri3d] done rendered=");
        p = usr::append_uint(done, p, rendered);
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
