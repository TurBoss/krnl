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

// Compact 8x8 monochrome bitmap font (MSB = leftmost pixel) for printable ASCII.
struct Glyph {
    char ch;
    uint8_t rows[8];
};

constexpr Glyph kFont[] = {
    {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
    {'!', {0x18,0x18,0x18,0x18,0x18,0x00,0x18,0x00}},
    {'$', {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}},
    {'(', {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}},
    {')', {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}},
    {'+', {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}},
    {'-', {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}},
    {'.', {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}},
    {'/', {0x06,0x0C,0x18,0x30,0x60,0x40,0x00,0x00}},
    {'0', {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}},
    {'1', {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}},
    {'2', {0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}},
    {'3', {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}},
    {'4', {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}},
    {'5', {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}},
    {'6', {0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}},
    {'7', {0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}},
    {'8', {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}},
    {'9', {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}},
    {':', {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00}},
    {'=', {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}},
    {'>', {0x60,0x30,0x18,0x0C,0x18,0x30,0x60,0x00}},
    {'?', {0x3C,0x66,0x06,0x1C,0x18,0x00,0x18,0x00}},
    {'A', {0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}},
    {'B', {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}},
    {'C', {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}},
    {'D', {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}},
    {'E', {0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00}},
    {'F', {0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00}},
    {'G', {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}},
    {'H', {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}},
    {'I', {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}},
    {'J', {0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}},
    {'K', {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}},
    {'L', {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}},
    {'M', {0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00}},
    {'N', {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}},
    {'O', {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}},
    {'P', {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}},
    {'Q', {0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}},
    {'R', {0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}},
    {'S', {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}},
    {'T', {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}},
    {'U', {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}},
    {'V', {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}},
    {'W', {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}},
    {'X', {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}},
    {'Y', {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}},
    {'Z', {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}},
    {'[', {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}},
    {']', {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}},
    {'_', {0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00}},
};

const uint8_t* lookup_glyph(char c) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    for (const auto& g : kFont) {
        if (g.ch == c) return g.rows;
    }
    return kFont[0].rows;
}

uint32_t parse_dec(const char* s, size_t* pos) {
    uint32_t v = 0;
    while (s[*pos] >= '0' && s[*pos] <= '9') {
        v = v * 10u + static_cast<uint32_t>(s[*pos] - '0');
        ++(*pos);
    }
    return v;
}

void fb_write_span(abi::IoRing& ring, int32_t dfd, uint32_t /*shm_id*/, char* /*shm_buf*/,
                   uint32_t off, const uint32_t* px, uint32_t count) {
    uint8_t tmp[32];
    if (count > 8) count = 8;
    const uint32_t bytes = count * 4u;
    for (uint32_t i = 0; i < count; ++i) {
        abi::wr_le32(tmp + i * 4u, px[i]);
    }
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(dfd),
                                reinterpret_cast<uintptr_t>(tmp), bytes, 0, 30);
    wr.aux[1] = off;
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(ring, wr);
}

void draw_char(abi::IoRing& ring, int32_t dfd, uint32_t shm_id, char* shm_buf,
               uint32_t pitch, uint32_t x, uint32_t y, char c, uint32_t fg, uint32_t bg) {
    const uint8_t* bits = lookup_glyph(c);
    uint32_t row_px[8];
    for (uint32_t r = 0; r < 8; ++r) {
        const uint8_t m = bits[r];
        for (uint32_t col = 0; col < 8; ++col) {
            row_px[col] = (m & (0x80u >> col)) ? fg : bg;
        }
        fb_write_span(ring, dfd, shm_id, shm_buf, (y + r) * pitch + x * 4u, row_px, 8);
    }
}

void draw_str(abi::IoRing& ring, int32_t cfd, int32_t dfd, uint32_t shm_id, char* shm_buf,
              uint32_t width, uint32_t height, uint32_t pitch, uint32_t* cx, uint32_t* cy,
              const char* s, uint32_t fg, uint32_t bg) {
    auto wrap_if_bottom = [&]() {
        if (*cy + 8 > height) {
            static constexpr char kClr[] = "clear 101820";
            for (size_t k = 0; k < sizeof(kClr) - 1; ++k) shm_buf[k] = kClr[k];
            abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cfd), 0, sizeof(kClr) - 1, 0, 31);
            wr.flags = abi::kSqeFlagShm;
            wr.aux[0] = shm_id;
            usr::ring_call(ring, wr);
            *cx = 0;
            *cy = 0;
        }
    };
    for (size_t i = 0; s[i] != '\0'; ++i) {
        if (s[i] == '\r') {
            *cx = 0;
            continue;
        }
        if (s[i] == '\n') {
            *cx = 0;
            *cy += 8;
            wrap_if_bottom();
            continue;
        }
        if (*cx + 8 > width) {
            *cx = 0;
            *cy += 8;
            wrap_if_bottom();
        }
        draw_char(ring, dfd, shm_id, shm_buf, pitch, *cx, *cy, s[i], fg, bg);
        *cx += 8;
    }
}

inline void close_fd(abi::IoRing& ring, int32_t fd) {
    if (fd >= 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 29));
    }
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

    // Read /proc/args to detect "--once" (self-test mode) vs interactive GUI loop.
    bool once_mode = false;
    {
        const int32_t afd = usr::p9_open(ring, "/proc/args", abi::kOpenRead);
        if (afd >= 0) {
            char abuf[128]{};
            const int32_t an = usr::p9_read(ring, afd, abuf, sizeof(abuf) - 1);
            close_fd(ring, afd);
            if (an > 0) {
                abuf[an] = '\0';
                for (int32_t i = 0; i + 5 < an; ++i) {
                    if (abuf[i] == '-' && abuf[i + 1] == '-' && abuf[i + 2] == 'o' &&
                        abuf[i + 3] == 'n' && abuf[i + 4] == 'c' && abuf[i + 5] == 'e') {
                        once_mode = true;
                        break;
                    }
                }
            }
        }
    }

    const int32_t cfd = usr::p9_open(ring, "/dev/fb0/ctl", abi::kOpenRead | abi::kOpenWrite);
    const int32_t dfd = usr::p9_open(ring, "/dev/fb0/data", abi::kOpenRead | abi::kOpenWrite);
    if (cfd < 0 || dfd < 0) {
        usr::queue_exit(ring, 2);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    // Parse WxHxBPP pitch=P from /dev/fb0/ctl.
    uint32_t width = 320, height = 200, pitch = 1280;
    {
        abi::Sqe crd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(cfd), 0, 128, 0, 10);
        crd.flags = abi::kSqeFlagShm;
        crd.aux[0] = static_cast<uint32_t>(shm_id);
        int32_t cn = abi::kErrAgain;
        while (cn == abi::kErrAgain) cn = usr::ring_call(ring, crd);
        if (cn > 0) {
            shm_buf[cn < 128 ? cn : 127] = '\0';
            size_t p = 0;
            const uint32_t w = parse_dec(shm_buf, &p);
            if (shm_buf[p] == 'x') {
                ++p;
                const uint32_t h = parse_dec(shm_buf, &p);
                if (w > 0 && h > 0) { width = w; height = h; pitch = w * 4u; }
            }
            for (size_t i = 0; shm_buf[i] != '\0'; ++i) {
                if (shm_buf[i] == 'p' && shm_buf[i + 1] == 'i' && shm_buf[i + 2] == 't' &&
                    shm_buf[i + 3] == 'c' && shm_buf[i + 4] == 'h' && shm_buf[i + 5] == '=') {
                    size_t pp = i + 6;
                    const uint32_t pt = parse_dec(shm_buf, &pp);
                    if (pt >= width * 4u) pitch = pt;
                    break;
                }
            }
        }
    }

    // Clear framebuffer to dark slate (0x101820) via /dev/fb0/ctl.
    {
        static constexpr char kClr[] = "clear 101820";
        for (size_t i = 0; i < sizeof(kClr) - 1; ++i) shm_buf[i] = kClr[i];
        abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cfd), 0, sizeof(kClr) - 1, 0, 11);
        wr.flags = abi::kSqeFlagShm;
        wr.aux[0] = static_cast<uint32_t>(shm_id);
        usr::ring_call(ring, wr);
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 12));
    }

    constexpr uint32_t kFg = 0x00E0F0FFu;
    constexpr uint32_t kBg = 0x00101820u;
    uint32_t cx = 0, cy = 0;
    draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy,
             "KRNL FBTERM\n$ ", kFg, kBg);

    const int32_t kfd = usr::p9_open(ring, "/dev/kbd", abi::kOpenRead);
    const int32_t mfd = usr::p9_open(ring, "/dev/mouse", abi::kOpenRead);
    const int32_t pty_ctl = usr::p9_open(ring, "/dev/pts/0/ctl", abi::kOpenRead | abi::kOpenWrite);
    const int32_t pty_m   = usr::p9_open(ring, "/dev/pts/0/master", abi::kOpenRead | abi::kOpenWrite);
    const int32_t pty_s   = once_mode ? usr::p9_open(ring, "/dev/pts/0/slave", abi::kOpenRead | abi::kOpenWrite) : -1;
    if (pty_ctl >= 0) {
        static constexpr char kRst[] = "reset";
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(pty_ctl),
                                           reinterpret_cast<uintptr_t>(kRst), sizeof(kRst) - 1, 0, 19));
    }
    int32_t sh_pid = -1;
    if (!once_mode && pty_m >= 0) {
        static constexpr char kShMod[]  = "sh";
        static constexpr char kShArgs[] = "sh --pty /dev/pts/0/slave";
        abi::Sqe sp = usr::make_sqe(abi::OpCode::kSpawn, 0, reinterpret_cast<uintptr_t>(kShMod),
                                    sizeof(kShMod) - 1, 2u, 27);
        sp.aux[0] = reinterpret_cast<uintptr_t>(kShArgs);
        sp.aux[1] = sizeof(kShArgs) - 1;
        sh_pid = usr::ring_call(ring, sp);
    }

    int32_t mx = static_cast<int32_t>(width / 2);
    int32_t my = static_cast<int32_t>(height / 2);
    bool cursor_drawn = false;
    bool running = true;

    auto str_eq = [](const char* a, const char* b) -> bool {
        while (*a && *b) { if (*a++ != *b++) return false; }
        return *a == '\0' && *b == '\0';
    };

    auto run_pty_cmd = [&](const char* cmd) {
        if (cmd[0] == '\0') {
            draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy, "$ ", kFg, kBg);
            return;
        }
        if (str_eq(cmd, "exit") || str_eq(cmd, "quit")) {
            running = false;
            return;
        }
        if (str_eq(cmd, "clear")) {
            static constexpr char kClr[] = "clear 101820";
            for (size_t i = 0; i < sizeof(kClr) - 1; ++i) shm_buf[i] = kClr[i];
            abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cfd), 0, sizeof(kClr) - 1, 0, 24);
            wr.flags = abi::kSqeFlagShm;
            wr.aux[0] = static_cast<uint32_t>(shm_id);
            usr::ring_call(ring, wr);
            cx = 0; cy = 0;
            draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy, "$ ", kFg, kBg);
            return;
        }
        if (str_eq(cmd, "help")) {
            draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy,
                     "CMDS: HELP UNAME FREE LSPCI CAT CLEAR EXIT\n$ ", kFg, kBg);
            return;
        }
        if (str_eq(cmd, "uname")) {
            draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy,
                     "KRNL PLANB\n$ ", kFg, kBg);
            return;
        }
        const char* read_path = nullptr;
        if (str_eq(cmd, "free")) read_path = "/proc/meminfo";
        else if (str_eq(cmd, "lspci")) read_path = "/dev/pci";
        else if (cmd[0] == 'c' && cmd[1] == 'a' && cmd[2] == 't' && cmd[3] == ' ' && cmd[4] != '\0') {
            read_path = cmd + 4;
        }
        if (read_path) {
            const int32_t rfd = usr::p9_open(ring, read_path, abi::kOpenRead);
            if (rfd >= 0) {
                char fbuf[192]{};
                const int32_t fn = usr::p9_read(ring, rfd, fbuf, sizeof(fbuf) - 1);
                close_fd(ring, rfd);
                if (fn > 0) {
                    fbuf[fn] = '\0';
                    draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy, fbuf, kFg, kBg);
                    if (fbuf[fn - 1] != '\n') {
                        draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy, "\n", kFg, kBg);
                    }
                }
            } else {
                draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy, "ENOENT\n", kFg, kBg);
            }
            draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy, "$ ", kFg, kBg);
            return;
        }
        draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf, width, height, pitch, &cx, &cy, "UNKNOWN\n$ ", kFg, kBg);
    };

    auto poll_input_once = [&]() -> bool {
        bool pty_handled = false;
        if (kfd >= 0) {
            abi::Sqe krd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(kfd), 0, 120, 0, 20);
            krd.flags = abi::kSqeFlagShm;
            krd.aux[0] = static_cast<uint32_t>(shm_id);
            int32_t kn = abi::kErrAgain;
            while (kn == abi::kErrAgain) kn = usr::ring_call(ring, krd);
            if (kn > 0) {
                const size_t n = static_cast<size_t>(kn) / sizeof(abi::InputEvent);
                const auto* evs = reinterpret_cast<const abi::InputEvent*>(shm_buf);
                for (size_t i = 0; i < n; ++i) {
                    if (evs[i].type == static_cast<uint16_t>(abi::InputEvType::kKey) &&
                        evs[i].value == 1 && evs[i].ascii != 0) {
                        const char ch = static_cast<char>(evs[i].ascii);
                        if (ch == '\b' || ch == 127) {
                            if (cx >= 8) {
                                cx -= 8;
                                draw_char(ring, dfd, static_cast<uint32_t>(shm_id), shm_buf, pitch, cx, cy, ' ', kFg, kBg);
                            }
                        } else {
                            char ch_s[2] = {ch, '\0'};
                            draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf,
                                     width, height, pitch, &cx, &cy, ch_s, kFg, kBg);
                        }
                        if (pty_m >= 0) {
                            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(pty_m),
                                                               reinterpret_cast<uintptr_t>(&ch), 1, 0, 25));
                        }
                    }
                }
            }
        }
        if (!once_mode && sh_pid > 0 && pty_m >= 0) {
            shm_buf[512] = '\0';
            abi::Sqe mrd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(pty_m), 0, 240, 0, 28);
            mrd.flags = abi::kSqeFlagShm;
            mrd.aux[0] = static_cast<uint32_t>(shm_id);
            mrd.offset = 512;
            int32_t pn = abi::kErrAgain;
            while (pn == abi::kErrAgain) pn = usr::ring_call(ring, mrd);
            if (pn > 0) {
                if (pn > 240) pn = 240;
                shm_buf[512 + pn] = '\0';
                draw_str(ring, cfd, dfd, static_cast<uint32_t>(shm_id), shm_buf,
                         width, height, pitch, &cx, &cy, shm_buf + 512, kFg, kBg);
            }
        }
        if (pty_s >= 0) {
            shm_buf[512] = '\0';
            abi::Sqe prd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(pty_s), 0, 120, 0, 26);
            prd.flags = abi::kSqeFlagShm;
            prd.aux[0] = static_cast<uint32_t>(shm_id);
            prd.offset = 512;
            int32_t pn = abi::kErrAgain;
            while (pn == abi::kErrAgain) pn = usr::ring_call(ring, prd);
            if (pn > 0 && shm_buf[512] != '\0') {
                char cmd[120]{};
                size_t cl = 0;
                while (cl + 1 < sizeof(cmd) && cl < static_cast<size_t>(pn) &&
                       shm_buf[512 + cl] != '\0' && shm_buf[512 + cl] != '\n' && shm_buf[512 + cl] != '\r') {
                    cmd[cl] = shm_buf[512 + cl];
                    ++cl;
                }
                cmd[cl] = '\0';
                run_pty_cmd(cmd);
                pty_handled = true;
            }
        }
        if (mfd >= 0) {
            abi::Sqe mrd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(mfd), 0, 120, 0, 21);
            mrd.flags = abi::kSqeFlagShm;
            mrd.aux[0] = static_cast<uint32_t>(shm_id);
            int32_t mn = abi::kErrAgain;
            while (mn == abi::kErrAgain) mn = usr::ring_call(ring, mrd);
            if (mn > 0) {
                if (cursor_drawn) {
                    uint32_t bg4[4] = {kBg, kBg, kBg, kBg};
                    for (uint32_t r = 0; r < 4; ++r) {
                        fb_write_span(ring, dfd, static_cast<uint32_t>(shm_id), shm_buf,
                                      (static_cast<uint32_t>(my) + r) * pitch + static_cast<uint32_t>(mx) * 4u,
                                      bg4, 4);
                    }
                }
                const size_t n = static_cast<size_t>(mn) / sizeof(abi::InputEvent);
                const auto* evs = reinterpret_cast<const abi::InputEvent*>(shm_buf);
                for (size_t i = 0; i < n; ++i) {
                    if (evs[i].type == static_cast<uint16_t>(abi::InputEvType::kRel)) {
                        if (evs[i].code == 0) mx += evs[i].value;
                        else if (evs[i].code == 1) my += evs[i].value;
                    }
                }
                if (mx < 0) mx = 0;
                if (my < 0) my = 0;
                if (mx + 4 >= static_cast<int32_t>(width)) mx = static_cast<int32_t>(width) - 5;
                if (my + 4 >= static_cast<int32_t>(height)) my = static_cast<int32_t>(height) - 5;
                uint32_t cur[4] = {0x00FFFFFFu, 0x00FFFFFFu, 0x00FFFFFFu, 0x00FFFFFFu};
                for (uint32_t r = 0; r < 4; ++r) {
                    fb_write_span(ring, dfd, static_cast<uint32_t>(shm_id), shm_buf,
                                  (static_cast<uint32_t>(my) + r) * pitch + static_cast<uint32_t>(mx) * 4u,
                                  cur, 4);
                }
                cursor_drawn = true;
            }
        }
        return pty_handled;
    };

    if (once_mode) {
        // Self-test: feed "uname\n" through /dev/pts/0/master -> slave -> framebuffer render.
        bool pty_ok = true;
        if (pty_m >= 0 && pty_s >= 0) {
            static constexpr char kTestCmd[] = "uname\n";
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(pty_m),
                                               reinterpret_cast<uintptr_t>(kTestCmd), sizeof(kTestCmd) - 1, 0, 27));
            pty_ok = poll_input_once();
        } else {
            poll_input_once();
        }
        // Verify rendered 'K' glyph at (0,0) has foreground pixels in /dev/fb0/data.
        abi::Sqe vrd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(dfd), 0, 32, 0, 22);
        vrd.flags = abi::kSqeFlagShm;
        vrd.aux[0] = static_cast<uint32_t>(shm_id);
        int32_t vn = abi::kErrAgain;
        while (vn == abi::kErrAgain) vn = usr::ring_call(ring, vrd);
        bool fg_found = false;
        if (vn >= 32) {
            for (int i = 0; i < 8; ++i) {
                if (abi::rd_le32(reinterpret_cast<const uint8_t*>(shm_buf + i * 4)) == kFg) {
                    fg_found = true;
                    break;
                }
            }
        }
        close_fd(ring, pty_s);
        close_fd(ring, pty_m);
        close_fd(ring, pty_ctl);
        close_fd(ring, kfd);
        close_fd(ring, mfd);
        close_fd(ring, dfd);
        close_fd(ring, cfd);
        usr::queue_exit(ring, (fg_found && pty_ok) ? 0 : 3);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    while (running) {
        poll_input_once();
        int32_t sr = abi::kErrAgain;
        while (sr == abi::kErrAgain) {
            sr = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 15, 23));
        }
    }
    close_fd(ring, pty_s);
    close_fd(ring, pty_m);
    close_fd(ring, pty_ctl);
    close_fd(ring, kfd);
    close_fd(ring, mfd);
    close_fd(ring, dfd);
    close_fd(ring, cfd);
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
