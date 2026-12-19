// Tiered GPU/2D desktop compositor (/wm/{status,session} + legacy /dev/wmctl)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/cursor.h"
#include "abi/wm.h"
#include "common/drm2d.h"
#include "common/ring_client.h"
#include "common/vec.h"
#include "region.h"

namespace {

constexpr uint32_t kTitleH = 22u;
constexpr uint32_t kBorder = 2u;
constexpr size_t   kMaxWins = 16u;
constexpr uint32_t kBgRgb = 0x161B26u;
constexpr uint32_t kFocusTitleRgb = 0x2B5B84u;
constexpr uint32_t kIdleTitleRgb  = 0x283040u;
constexpr uint32_t kBorderRgb     = 0x465468u;
constexpr uint32_t kClientBgRgb   = 0x10141Eu;

enum WmNode : uint32_t {
    kNodeRootDir = 1u,
    kNodeStatus  = 2u,
    kNodeSessionBase = 16u, // fid >= 16: per-client /wm/session open
};

bool eq_str(const char* s, size_t n, const char* lit) {
    size_t i = 0;
    while (lit[i] != '\0') {
        if (i >= n || s[i] != lit[i]) return false;
        ++i;
    }
    return i == n;
}

bool starts_with(const char* s, size_t len, const char* pfx) {
    size_t i = 0;
    while (pfx[i] != '\0') {
        if (i >= len || s[i] != pfx[i]) return false;
        ++i;
    }
    return true;
}

uint32_t parse_dec(const char* s, size_t len, size_t* pos) {
    while (*pos < len && (s[*pos] == ' ' || s[*pos] == '\t')) ++(*pos);
    uint32_t v = 0;
    while (*pos < len && s[*pos] >= '0' && s[*pos] <= '9') {
        v = v * 10u + static_cast<uint32_t>(s[(*pos)++] - '0');
    }
    return v;
}

bool read_file(usr::SharedPage& page, int32_t fd, usr::Vec<char>& out) {
    out.clear();
    int32_t n;
    while ((n = page.read(fd, out.size())) > 0)
        if (!out.append(page.data(), static_cast<size_t>(n))) return false;
    return n == 0 && !out.empty();
}

struct Window {
    bool     used = false;
    uint32_t id = 0;
    uint32_t session_fid = 0; // 0 for legacy /dev/wmctl windows
    uint32_t owner_pid = 0;
    uint32_t flags = abi::kWmFlagOpaque;
    int32_t  x = 24, y = 36;  // client content top-left
    uint32_t w = 320, h = 240;
    uint32_t bo[2]{0u, 0u};   // imported GEM handles (double-buffered)
    uint32_t bo_w[2]{0u, 0u};
    uint32_t bo_h[2]{0u, 0u};
    uint32_t active_slot = 0u;
    bool     has_buf = false;
    char     title[32]{};

    wm::Rect content_rect() const { return wm::Rect::xywh(x, y, static_cast<int32_t>(w), static_cast<int32_t>(h)); }

    wm::Rect frame_rect() const {
        if (flags & abi::kWmFlagBorderless) return content_rect();
        return wm::Rect{
            x - static_cast<int32_t>(kBorder),
            y - static_cast<int32_t>(kTitleH),
            x + static_cast<int32_t>(w) + static_cast<int32_t>(kBorder),
            y + static_cast<int32_t>(h) + static_cast<int32_t>(kBorder),
        };
    }
};

struct Compositor {
    abi::IoRing* ring = nullptr;
    usr::Drm2d*  drm = nullptr;
    bool         drm_ready = false;
    uint32_t     width = 640, height = 480;
    uint32_t     tier = 1u;
    uint32_t     scan_bo[2]{0u, 0u};
    uint32_t     back_idx = 0u;
    bool         double_buf = false;
    uint32_t     next_win_id = 1u;
    uint32_t     next_session_fid = kNodeSessionBase;
    uint32_t     frames = 0u;
    int32_t      focused_id = 0;
    bool         hw_cursor = false;
    int32_t      cur_x = 320, cur_y = 240;
    usr::Vec<char> cursor_file;

    Window       wins[kMaxWins]{};
    uint32_t     z_order[kMaxWins]{}; // indices into wins[], 0 = topmost
    size_t       z_count = 0;

    void init_gpu() {
        if (!drm || !drm->open()) return;
        drm_ready = true;
        if (drm->width > 0 && drm->height > 0) {
            width = drm->width;
            height = drm->height;
        }
        cur_x = static_cast<int32_t>(width / 2u);
        cur_y = static_cast<int32_t>(height / 2u);
        tier = (drm->caps & (abi::kDrmCapCompositeHw | abi::kDrmCapPipeHw)) ? 2u : 1u;
        // Double-buffered VRAM scanout BOs for tear-free Tier 2 compositing.
        if (drm->caps & abi::kDrmCapHwScanout) {
            const uint32_t flags = abi::kGemFlagVram | abi::kGemFlagScanout;
            scan_bo[0] = drm->create(abi::Fmt2d::kXrgb8888, width, height, 0, flags);
            scan_bo[1] = drm->create(abi::Fmt2d::kXrgb8888, width, height, 0, flags);
            if (scan_bo[0] && scan_bo[1]) {
                double_buf = true;
            } else {
                if (scan_bo[0]) drm->destroy(scan_bo[0]);
                if (scan_bo[1]) drm->destroy(scan_bo[1]);
                scan_bo[0] = scan_bo[1] = 0u;
            }
        }
    }

    int find_win_idx(uint32_t win_id) const {
        for (size_t i = 0; i < kMaxWins; ++i)
            if (wins[i].used && wins[i].id == win_id) return static_cast<int>(i);
        return -1;
    }

    void raise_idx(uint32_t idx) {
        size_t pos = z_count;
        for (size_t i = 0; i < z_count; ++i)
            if (z_order[i] == idx) { pos = i; break; }
        if (pos == z_count) {
            for (size_t i = z_count; i > 0; --i) z_order[i] = z_order[i - 1u];
            z_order[0] = idx;
            ++z_count;
        } else {
            for (size_t i = pos; i > 0; --i) z_order[i] = z_order[i - 1u];
            z_order[0] = idx;
        }
        focused_id = static_cast<int32_t>(wins[idx].id);
    }

    void remove_from_z(uint32_t idx) {
        for (size_t i = 0; i < z_count; ++i) {
            if (z_order[i] == idx) {
                for (size_t j = i + 1u; j < z_count; ++j) z_order[j - 1u] = z_order[j];
                --z_count;
                break;
            }
        }
        focused_id = (z_count > 0) ? static_cast<int32_t>(wins[z_order[0]].id) : 0;
    }

    void release_win_bos(Window& w) {
        if (!drm_ready || !drm) return;
        for (uint32_t s = 0; s < 2u; ++s) {
            if (w.bo[s]) {
                drm->destroy(w.bo[s]);
                w.bo[s] = 0u;
                w.bo_w[s] = w.bo_h[s] = 0u;
            }
        }
        w.has_buf = false;
    }

    // Place windows side-by-side automatically so 2+ 3D clients are immediately visible next to each other.
    void choose_placement(uint32_t w, uint32_t h, int32_t* out_x, int32_t* out_y) const {
        if (z_count == 0) {
            *out_x = 24;
            *out_y = 40;
            return;
        }
        // Try placing immediately to the right of the rightmost window on the top row.
        int32_t right_edge = 24;
        for (size_t i = 0; i < z_count; ++i) {
            const Window& other = wins[z_order[i]];
            if (other.y < 120) {
                const int32_t re = other.x + static_cast<int32_t>(other.w) + 24;
                if (re > right_edge) right_edge = re;
            }
        }
        if (right_edge + static_cast<int32_t>(w) + 16 <= static_cast<int32_t>(width)) {
            *out_x = right_edge;
            *out_y = 40;
            return;
        }
        const int32_t step = static_cast<int32_t>((z_count % 6u) * 32u);
        *out_x = 32 + step;
        *out_y = 48 + step;
        if (*out_x + static_cast<int32_t>(w) > static_cast<int32_t>(width)) *out_x = 16;
        if (*out_y + static_cast<int32_t>(h) > static_cast<int32_t>(height)) *out_y = 32;
    }

    int32_t create_window(uint32_t session_fid, uint32_t pid, uint32_t w, uint32_t h,
                          uint32_t flags, const char* title) {
        size_t slot = kMaxWins;
        for (size_t i = 0; i < kMaxWins; ++i)
            if (!wins[i].used) { slot = i; break; }
        if (slot == kMaxWins) return abi::kErrNoMem;

        Window& win = wins[slot];
        win = Window{};
        win.used = true;
        win.id = next_win_id++;
        win.session_fid = session_fid;
        win.owner_pid = pid;
        win.flags = flags;
        win.w = (w >= 32u && w <= width) ? w : 320u;
        win.h = (h >= 32u && h <= height) ? h : 240u;
        choose_placement(win.w, win.h, &win.x, &win.y);
        if (title) {
            for (size_t i = 0; i < sizeof(win.title) - 1u && title[i]; ++i) win.title[i] = title[i];
        }
        raise_idx(static_cast<uint32_t>(slot));
        composite();
        return static_cast<int32_t>(win.id);
    }

    int32_t destroy_window(uint32_t win_id, uint32_t session_fid) {
        const int idx = find_win_idx(win_id);
        if (idx < 0) return abi::kErrNoEnt;
        if (session_fid != 0u && wins[idx].session_fid != session_fid) return abi::kErrPerm;
        release_win_bos(wins[idx]);
        wins[idx] = Window{};
        remove_from_z(static_cast<uint32_t>(idx));
        composite();
        return 0;
    }

    void close_session(uint32_t session_fid) {
        bool changed = false;
        for (size_t i = 0; i < kMaxWins; ++i) {
            if (wins[i].used && wins[i].session_fid == session_fid) {
                release_win_bos(wins[i]);
                wins[i] = Window{};
                remove_from_z(static_cast<uint32_t>(i));
                changed = true;
            }
        }
        if (changed) composite();
    }

    void emit_fill(uint32_t dst_bo, wm::Rect r, uint32_t rgb) {
        if (r.empty() || !drm_ready || !drm) return;
        if (drm->room() < 16u) (void)drm->submit();
        drm->begin(abi::GpuCmdOp::kFillRect);
        drm->put(dst_bo, static_cast<uint32_t>(r.x0), static_cast<uint32_t>(r.y0),
                 static_cast<uint32_t>(r.width()), static_cast<uint32_t>(r.height()), rgb);
        drm->end();
    }

    void emit_blit(uint32_t dst_bo, uint32_t src_bo, int32_t dx, int32_t dy,
                   int32_t sx, int32_t sy, int32_t w, int32_t h) {
        if (w <= 0 || h <= 0 || !drm_ready || !drm) return;
        if (drm->room() < 16u) (void)drm->submit();
        drm->begin(abi::GpuCmdOp::kBlit2d);
        drm->put(dst_bo, src_bo,
                 static_cast<uint32_t>(dx), static_cast<uint32_t>(dy),
                 static_cast<uint32_t>(sx), static_cast<uint32_t>(sy),
                 static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        drm->end();
    }

    void composite() {
        if (!drm_ready || !drm) return;
        const uint32_t dst_bo = double_buf ? scan_bo[back_idx] : abi::kDrmHandleScanout;
        const wm::Rect screen{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};

        // 1. Compute exact visible regions front-to-back (occlusion culling for opaque windows).
        wm::Region<64> bg_vis{};
        bg_vis.set(screen);
        wm::Region<64> win_vis[kMaxWins]{};
        for (size_t zi = 0; zi < z_count; ++zi) {
            const Window& w = wins[z_order[zi]];
            const wm::Rect fr = wm::intersect(w.frame_rect(), screen);
            win_vis[zi].set(fr);
            for (size_t above = 0; above < zi; ++above) {
                const Window& aw = wins[z_order[above]];
                if (aw.flags & abi::kWmFlagOpaque) win_vis[zi].subtract(aw.frame_rect());
            }
            if (w.flags & abi::kWmFlagOpaque) bg_vis.subtract(fr);
        }

        // 2. Fill visible desktop background rects (zero overdraw under opaque windows).
        for (size_t i = 0; i < bg_vis.count; ++i) emit_fill(dst_bo, bg_vis.rects[i], kBgRgb);

        // 3. Draw windows back-to-front clipped to their visible regions.
        for (size_t rev = z_count; rev > 0; --rev) {
            const size_t zi = rev - 1u;
            const Window& w = wins[z_order[zi]];
            const wm::Region<64>& vis = win_vis[zi];
            if (vis.empty()) continue;

            const wm::Rect cr = w.content_rect();
            const bool focused = (static_cast<int32_t>(w.id) == focused_id);

            // Decorations (titlebar + border) clipped to visible region
            if ((w.flags & abi::kWmFlagBorderless) == 0u) {
                const wm::Rect fr = w.frame_rect();
                const wm::Rect title_r{fr.x0, fr.y0, fr.x1, cr.y0};
                const wm::Rect left_r{fr.x0, cr.y0, cr.x0, fr.y1};
                const wm::Rect right_r{cr.x1, cr.y0, fr.x1, fr.y1};
                const wm::Rect bot_r{cr.x0, cr.y1, cr.x1, fr.y1};
                const uint32_t trgb = focused ? kFocusTitleRgb : kIdleTitleRgb;
                for (size_t i = 0; i < vis.count; ++i) {
                    emit_fill(dst_bo, wm::intersect(vis.rects[i], title_r), trgb);
                    emit_fill(dst_bo, wm::intersect(vis.rects[i], left_r), kBorderRgb);
                    emit_fill(dst_bo, wm::intersect(vis.rects[i], right_r), kBorderRgb);
                    emit_fill(dst_bo, wm::intersect(vis.rects[i], bot_r), kBorderRgb);
                }
            }

            // Client content: zero-copy GPU blit from imported BO (or solid placeholder if no buffer yet)
            const uint32_t src_bo = w.has_buf ? w.bo[w.active_slot] : 0u;
            const uint32_t bw = w.has_buf ? w.bo_w[w.active_slot] : 0u;
            const uint32_t bh = w.has_buf ? w.bo_h[w.active_slot] : 0u;
            for (size_t i = 0; i < vis.count; ++i) {
                const wm::Rect sub = wm::intersect(vis.rects[i], cr);
                if (sub.empty()) continue;
                if (src_bo != 0u && bw > 0u && bh > 0u) {
                    const int32_t sx = sub.x0 - cr.x0;
                    const int32_t sy = sub.y0 - cr.y0;
                    const int32_t max_w = static_cast<int32_t>(bw) - sx;
                    const int32_t max_h = static_cast<int32_t>(bh) - sy;
                    const int32_t cw = sub.width() < max_w ? sub.width() : max_w;
                    const int32_t ch = sub.height() < max_h ? sub.height() : max_h;
                    if (cw > 0 && ch > 0) emit_blit(dst_bo, src_bo, sub.x0, sub.y0, sx, sy, cw, ch);
                } else {
                    emit_fill(dst_bo, sub, kClientBgRgb);
                }
            }
        }

        (void)drm->submit();
        if (double_buf) {
            (void)drm->page_flip(dst_bo);
            back_idx ^= 1u;
        }
        ++frames;
    }

    int32_t handle_wm_req(uint32_t session_fid, uint32_t pid, const abi::WmReq& req, int32_t pass_fd) {
        const auto op = static_cast<abi::WmOp>(req.op);
        if (op == abi::WmOp::kCreateWindow) {
            return create_window(session_fid, pid, req.width, req.height, req.flags, req.title);
        }
        if (op == abi::WmOp::kDestroyWindow) {
            return destroy_window(req.win_id, session_fid);
        }
        if (op == abi::WmOp::kAttachBuffer) {
            if (pass_fd < 0 || req.slot > 1u || !drm_ready || !drm) {
                if (pass_fd >= 0) (void)usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pass_fd), 0, 0, 0, 109));
                return abi::kErrInval;
            }
            const int idx = find_win_idx(req.win_id);
            if (idx < 0 || wins[idx].session_fid != session_fid) {
                (void)usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pass_fd), 0, 0, 0, 109));
                return idx < 0 ? abi::kErrNoEnt : abi::kErrPerm;
            }
            abi::DrmResp dr{};
            dr.status = -91;
            const uint32_t h = drm->import_bo(pass_fd, &dr);
            (void)usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pass_fd), 0, 0, 0, 109));
            if (h == 0u) return dr.status ? dr.status : -92;
            Window& w = wins[idx];
            if (w.bo[req.slot] && w.bo[req.slot] != h) drm->destroy(w.bo[req.slot]);
            w.bo[req.slot] = h;
            w.bo_w[req.slot] = dr.width ? dr.width : req.width;
            w.bo_h[req.slot] = dr.height ? dr.height : req.height;
            return 0;
        }
        if (op == abi::WmOp::kCommit) {
            if (req.slot > 1u) return abi::kErrInval;
            const int idx = find_win_idx(req.win_id);
            if (idx < 0 || wins[idx].session_fid != session_fid) return idx < 0 ? abi::kErrNoEnt : abi::kErrPerm;
            Window& w = wins[idx];
            if (w.bo[req.slot] == 0u) return abi::kErrInval;
            w.active_slot = req.slot;
            w.has_buf = true;
            composite();
            return 0;
        }
        if (op == abi::WmOp::kMoveWindow) {
            const int idx = find_win_idx(req.win_id);
            if (idx < 0 || wins[idx].session_fid != session_fid) return idx < 0 ? abi::kErrNoEnt : abi::kErrPerm;
            wins[idx].x = req.x;
            wins[idx].y = req.y;
            composite();
            return 0;
        }
        if (op == abi::WmOp::kRaiseWindow) {
            const int idx = find_win_idx(req.win_id);
            if (idx < 0) return abi::kErrNoEnt;
            raise_idx(static_cast<uint32_t>(idx));
            composite();
            return 0;
        }
        return abi::kErrInval;
    }

    size_t format_status(char* out, size_t cap) const {
        (void)cap;
        size_t p = 0;
        p = usr::append_str(out, p, "wm-srv tier=");
        p = usr::append_uint(out, p, tier);
        p = usr::append_str(out, p, " screen=");
        p = usr::append_uint(out, p, width);
        out[p++] = 'x';
        p = usr::append_uint(out, p, height);
        p = usr::append_str(out, p, " dbuf=");
        p = usr::append_uint(out, p, double_buf ? 1u : 0u);
        p = usr::append_str(out, p, " wins=");
        p = usr::append_uint(out, p, static_cast<uint32_t>(z_count));
        p = usr::append_str(out, p, " frames=");
        p = usr::append_uint(out, p, frames);
        out[p++] = '\n';
        for (size_t zi = 0; zi < z_count; ++zi) {
            const Window& w = wins[z_order[zi]];
            p = usr::append_str(out, p, "  win=");
            p = usr::append_uint(out, p, w.id);
            p = usr::append_str(out, p, " pid=");
            p = usr::append_uint(out, p, w.owner_pid);
            p = usr::append_str(out, p, " rect=");
            p = usr::append_uint(out, p, static_cast<uint32_t>(w.x > 0 ? w.x : 0));
            out[p++] = ',';
            p = usr::append_uint(out, p, static_cast<uint32_t>(w.y > 0 ? w.y : 0));
            out[p++] = ' ';
            p = usr::append_uint(out, p, w.w);
            out[p++] = 'x';
            p = usr::append_uint(out, p, w.h);
            p = usr::append_str(out, p, " bo=");
            p = usr::append_uint(out, p, w.has_buf ? w.bo[w.active_slot] : 0u);
            if (w.title[0]) {
                p = usr::append_str(out, p, " title=");
                p = usr::append_str(out, p, w.title);
            }
            out[p++] = '\n';
        }
        return p;
    }
};

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    usr::Drm2d drm(ring);
    Compositor wm{};
    wm.ring = &ring;
    wm.drm = &drm;
    wm.init_gpu();

    // Load cursor asset if available
    usr::SharedPage page(ring);
    const int32_t cfd = usr::p9_open(ring, "/boot/cursor.cur", abi::kOpenRead);
    if (cfd >= 0) {
        (void)read_file(page, cfd, wm.cursor_file);
        (void)usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(cfd), 0, 0, 0, 102));
    }

    static constexpr char kWmPrefix[] = "/wm";
    static constexpr char kLegacyPath[] = "/dev/wmctl";
    const int32_t ep_wm = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kWmPrefix), sizeof(kWmPrefix) - 1,
        abi::kServePrefix, 100));
    const int32_t ep_legacy = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kLegacyPath), sizeof(kLegacyPath) - 1,
        0, 101));

    usr::ClientShmWindow shm_win{};
    char status_buf[2048]{};
    abi::IpcMsg msg{};

    for (;;) {
        const abi::Sqe recv = usr::make_sqe(abi::OpCode::kIpcRecv, abi::kIpcRecvAny,
                                            reinterpret_cast<uintptr_t>(&msg), sizeof(msg), 0, 103);
        if (usr::ipc_recv(ring, recv) <= 0) continue;

        const int32_t ep = static_cast<int32_t>(msg.reserved & 0xFFFFu);
        const auto op = static_cast<abi::OpCode>(msg.op);
        const int32_t pass_fd = ((msg.reserved & abi::kIpcFlagPassFd) != 0 && msg.file_offset != 0xFFFFFFFFull)
                                    ? static_cast<int32_t>(msg.file_offset)
                                    : -1;
        int32_t reply_code = abi::kErrNotImpl;

        if (ep == ep_wm) {
            if (op == abi::OpCode::kOpen || op == abi::OpCode::kStat) {
                const usr::IpcPathView path(ring, msg);
                const char* p = path.data();
                size_t n = path.len();
                while (n > 0u && *p == '/') { ++p; --n; }
                while (n > 0u && p[n - 1u] == '/') --n;
                if (n == 0u || eq_str(p, n, ".")) {
                    reply_code = (op == abi::OpCode::kStat) ? static_cast<int32_t>(2u << 28) : static_cast<int32_t>(kNodeRootDir);
                } else if (eq_str(p, n, "status")) {
                    reply_code = (op == abi::OpCode::kStat) ? static_cast<int32_t>(4u << 28) : static_cast<int32_t>(kNodeStatus);
                } else if (eq_str(p, n, "session")) {
                    reply_code = (op == abi::OpCode::kStat) ? static_cast<int32_t>(4u << 28)
                                                            : static_cast<int32_t>(wm.next_session_fid++);
                } else {
                    reply_code = abi::kErrNoEnt;
                }
            } else if (op == abi::OpCode::kClose) {
                if (msg.fid >= kNodeSessionBase) wm.close_session(msg.fid);
                reply_code = 0;
            } else if (op == abi::OpCode::kRead) {
                char* buf = msg.shm_id ? shm_win.map(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
                if (!buf) {
                    reply_code = abi::kErrInval;
                } else if (msg.fid == kNodeRootDir) {
                    static constexpr char kList[] = "session\nstatus\n";
                    reply_code = static_cast<int32_t>(usr::read_slice(kList, sizeof(kList) - 1, msg.file_offset, buf + msg.shm_offset, msg.len));
                } else if (msg.fid == kNodeStatus) {
                    const size_t n = wm.format_status(status_buf, sizeof(status_buf));
                    reply_code = static_cast<int32_t>(usr::read_slice(status_buf, n, msg.file_offset, buf + msg.shm_offset, msg.len));
                } else {
                    reply_code = 0;
                }
            } else if (op == abi::OpCode::kWrite && msg.fid >= kNodeSessionBase) {
                const char* src = nullptr;
                if (msg.shm_id != 0) {
                    char* base = shm_win.map(ring, msg.shm_id, msg.shm_offset, msg.len);
                    if (base) src = base + msg.shm_offset;
                } else if (msg.len <= sizeof(msg.data)) {
                    src = msg.data;
                }
                if (!src || msg.len < sizeof(abi::WmReq)) {
                    if (pass_fd >= 0) (void)usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pass_fd), 0, 0, 0, 109));
                    reply_code = abi::kErrInval;
                } else {
                    abi::WmReq req{};
                    __builtin_memcpy(&req, src, sizeof(req));
                    reply_code = wm.handle_wm_req(msg.fid, msg.client_id, req, pass_fd);
                }
            } else if (pass_fd >= 0) {
                (void)usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pass_fd), 0, 0, 0, 109));
            }
        } else if (ep == ep_legacy) {
            if (op == abi::OpCode::kRead) {
                char* buf = msg.shm_id ? shm_win.map(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
                if (!buf) {
                    reply_code = abi::kErrInval;
                } else {
                    const size_t n = wm.format_status(status_buf, sizeof(status_buf));
                    reply_code = static_cast<int32_t>(usr::read_slice(status_buf, n, msg.file_offset, buf + msg.shm_offset, msg.len));
                }
            } else if (op == abi::OpCode::kWrite) {
                const char* src = msg.shm_id ? shm_win.map(ring, msg.shm_id, msg.shm_offset, msg.len) : msg.data;
                if (src && msg.shm_id) src += msg.shm_offset;
                const size_t n = msg.shm_id ? msg.len : (msg.len <= sizeof(msg.data) ? msg.len : sizeof(msg.data));
                if (src && starts_with(src, n, "open ")) {
                    size_t pos = 5u;
                    const uint32_t w = parse_dec(src, n, &pos);
                    const uint32_t h = parse_dec(src, n, &pos);
                    reply_code = wm.create_window(0u, msg.client_id, w ? w : 320u, h ? h : 240u, abi::kWmFlagOpaque, "win") > 0
                                     ? static_cast<int32_t>(n) : abi::kErrNoMem;
                } else if (src && starts_with(src, n, "close ")) {
                    size_t pos = 6u;
                    const uint32_t id = parse_dec(src, n, &pos);
                    reply_code = wm.destroy_window(id, 0u) == 0 ? static_cast<int32_t>(n) : abi::kErrNoEnt;
                } else {
                    reply_code = static_cast<int32_t>(n);
                }
            }
        }

        (void)usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0,
                                                 static_cast<uint32_t>(reply_code), 104));
    }
}
